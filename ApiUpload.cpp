#include "ApiUpload.h"
#include "Settings.h"
#include "Timing.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <time.h>

static const unsigned long RETRY_MS = 5000;
static unsigned long lastAttemptMs = 0;
static int lastHttpCode = 0;
static String lastResult = "not started";

static bool isQueueFile(const String& name) {
  return name.indexOf("apiq_") >= 0 && name.endsWith(".json");
}

static uint16_t pendingCount() {
  uint16_t n = 0;
  File root = LittleFS.open("/");
  if (!root) return 0;
  for (File f = root.openNextFile(); f; f = root.openNextFile()) {
    if (isQueueFile(String(f.name()))) n++;
    f.close();
  }
  root.close();
  return n;
}

static String firstPendingPath() {
  File root = LittleFS.open("/");
  if (!root) return "";
  String found;
  for (File f = root.openNextFile(); f; f = root.openNextFile()) {
    String name = String(f.name());
    f.close();
    if (isQueueFile(name)) { found = name; break; }
  }
  root.close();
  if (found.length() && found[0] != '/') found = "/" + found;
  return found;
}

static String isoUtcNow() {
  time_t now = time(nullptr);
  if (now < 1700000000) return "";
  struct tm t;
  gmtime_r(&now, &t);
  char b[28];
  strftime(b, sizeof(b), "%Y-%m-%dT%H:%M:%SZ", &t);
  return String(b);
}

static String eventIdNow() {
  String s = settings.apiEventId;
  s.trim();
  if (s.length()) return s;

  time_t now = time(nullptr);
  if (now < 1700000000) return "";
  struct tm t;
  localtime_r(&now, &t);
  char b[16];
  strftime(b, sizeof(b), "%Y-%m-%d", &t);
  return String(b);
}

static void addLane(JsonObject out, LaneId id) {
  const LaneData& L = race.lanes[id];
  const bool hasData = L.nextDogToStart > 0 || L.finishedCount > 0;

  out["status"] = hasData ? "final" : "idle";
  if (L.nextDogToStart > 0) out["start"] = L.startTimeSec;
  else out["start"] = nullptr;

  JsonArray times = out.createNestedArray("times");
  for (uint8_t i=0; i<L.finishedCount; ++i) times.add(L.dogTimes[i]);

  if (L.finishedCount > 0) out["total"] = get_total_time(id);
  else out["total"] = nullptr;

  out["reason"] = "finish_button";
  out["reset"] = false;
}

static bool postPayload(const String& payload) {
  String url = settings.apiUrl;
  url.trim();
  if (!settings.apiKey.length()) { lastResult = "pending: API key not set"; return false; }
  if (WiFi.status() != WL_CONNECTED) { lastResult = "pending: Wi-Fi offline"; return false; }

  HTTPClient http;
  http.setTimeout(1500);
  WiFiClient plain;
  WiFiClientSecure secure;
  bool ok = false;

  if (url.startsWith("https://")) {
    secure.setInsecure();
    ok = http.begin(secure, url);
  } else if (url.startsWith("http://")) {
    ok = http.begin(plain, url);
  }
  if (!ok) { lastResult = "pending: invalid API URL"; return false; }

  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Device-Id", "timingbox" + String(settings.apiUnitNumber));
  http.addHeader("X-API-Key", settings.apiKey);

  const int code = http.POST(payload);
  lastHttpCode = code;
  String body = code > 0 ? http.getString() : "";
  body.trim();
  if (body.length() > 100) body = body.substring(0,100) + "...";
  http.end();

  if (code >= 200 && code < 300) {
    lastResult = "sent: HTTP " + String(code);
    return true;
  }
  lastResult = code > 0 ? "pending: HTTP " + String(code) : "pending: HTTP error " + String(code);
  if (body.length()) lastResult += " " + body;
  return false;
}

void apiupload_begin() {
  LittleFS.begin();
  configTzTime("MST7", "pool.ntp.org", "time.cloudflare.com");
  lastResult = pendingCount() ? "pending queue restored" : "ready";
}

void apiupload_queue_final() {
  if (!settings.apiUploadEnabled) {
    lastResult = "upload disabled; race saved locally";
    return;
  }

  String eventId = eventIdNow();
  if (!eventId.length()) {
    lastResult = "not queued: set Event ID or connect for time sync";
    return;
  }

  settings.apiRunCounter++;
  if (!settings.apiRunCounter) settings.apiRunCounter = 1;
  const uint32_t run = settings.apiRunCounter;
  settings_save();

  DynamicJsonDocument doc(4096);
  doc["unit"] = settings.apiUnitNumber;
  doc["eventId"] = eventId;
  doc["run"] = run;
  doc["status"] = "final";
  doc["rev"] = 1;
  doc["fw"] = settings.version;

  String ts = isoUtcNow();
  if (ts.length()) doc["finishedAt"] = ts;
  else doc["finishedAt"] = nullptr;

  JsonObject lanes = doc.createNestedObject("lanes");
  addLane(lanes.createNestedObject("left"), LEFT_LANE);
  addLane(lanes.createNestedObject("right"), RIGHT_LANE);

  char path[32];
  snprintf(path, sizeof(path), "/apiq_%lu.json", (unsigned long)run);
  File f = LittleFS.open(path, "w");
  if (!f || serializeJson(doc, f) == 0) {
    if (f) f.close();
    lastResult = "ERROR: API queue write failed";
    return;
  }
  f.close();
  lastResult = "queued run " + String(run);
}

void apiupload_tick() {
  if (!settings.apiUploadEnabled) return;
  if (race.state != RS_IDLE && race.state != RS_ENDED) return;

  unsigned long now = millis();
  if (now - lastAttemptMs < RETRY_MS) return;
  lastAttemptMs = now;

  String path = firstPendingPath();
  if (!path.length()) return;

  File f = LittleFS.open(path, "r");
  if (!f) return;
  String payload = f.readString();
  f.close();

  if (postPayload(payload)) LittleFS.remove(path);
}

String apiupload_status_json() {
  StaticJsonDocument<768> d;
  d["enabled"] = settings.apiUploadEnabled;
  d["unit"] = settings.apiUnitNumber;
  d["deviceHeader"] = "timingbox" + String(settings.apiUnitNumber);
  d["eventId"] = settings.apiEventId;
  d["pending"] = pendingCount();
  d["lastHttpCode"] = lastHttpCode;
  d["lastResult"] = lastResult;
  d["runCounter"] = settings.apiRunCounter;
  String out;
  serializeJson(d, out);
  return out;
}

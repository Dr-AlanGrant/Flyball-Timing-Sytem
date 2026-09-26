#include "ApiUpload.h"
#include "Settings.h"
#include "Timing.h"

#include <ArduinoJson.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

static SemaphoreHandle_t gApiMutex = nullptr;
static String gLastResult = "not started";
static volatile uint32_t gNextAttemptMs = 0;

static const uint32_t RETRY_MS = 15000;
static const uint32_t NEXT_ITEM_MS = 250;
static const uint32_t AFTER_RACE_DELAY_MS = 750;
static const char* DEVICE_HEADER = "Light Tree Pero";

static bool lockApi(uint32_t ms = 250) {
  if (!gApiMutex) return false;
  return xSemaphoreTake(gApiMutex, pdMS_TO_TICKS(ms)) == pdTRUE;
}

static void unlockApi() {
  if (gApiMutex) xSemaphoreGive(gApiMutex);
}

static bool isQueueFile(const String& name) {
  return name.indexOf("apiq_") >= 0 && name.endsWith(".json");
}

static uint16_t pendingCountLocked() {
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

static String firstPendingPathLocked() {
  File root = LittleFS.open("/");
  if (!root) return "";

  String found;
  for (File f = root.openNextFile(); f; f = root.openNextFile()) {
    String name = String(f.name());
    f.close();
    if (isQueueFile(name)) {
      found = name;
      break;
    }
  }
  root.close();

  if (found.length() && found[0] != '/') found = "/" + found;
  return found;
}

static bool parseHttpsUrl(const String& url, String& host, String& path) {
  const char* prefix = "https://";
  if (!url.startsWith(prefix)) return false;

  const int start = 8;
  const int slash = url.indexOf('/', start);
  host = (slash < 0) ? url.substring(start) : url.substring(start, slash);
  path = (slash < 0) ? "/" : url.substring(slash);
  host.trim();

  return host.length() > 0;
}

static void addLane(JsonObject out, LaneId id) {
  const LaneData& L = race.lanes[id];
  const bool hasData = L.nextDogToStart > 0 || L.finishedCount > 0;

  out["status"] = hasData ? "final" : "idle";

  if (L.nextDogToStart > 0) out["start"] = L.startTimeSec;
  else out["start"] = nullptr;

  JsonArray times = out.createNestedArray("times");
  for (uint8_t i = 0; i < L.finishedCount; ++i) {
    times.add(L.dogTimes[i]);
  }

  JsonArray faults = out.createNestedArray("faults");
  for (uint8_t i = 0; i < L.nextDogToStart; ++i) {
    if (!L.dogFaults[i]) continue;
    JsonObject fault = faults.createNestedObject();
    fault["dog"] = i + 1;
    fault["type"] = (i == 0) ? "early_start" : "early_pass";
  }

  if (L.finishedCount > 0) out["total"] = get_total_time(id);
  else out["total"] = nullptr;

  out["reason"] = "finish_button";
  out["reset"] = false;
}

void apiupload_begin() {
  LittleFS.begin();
  if (!gApiMutex) gApiMutex = xSemaphoreCreateMutex();

  if (lockApi()) {
    const uint16_t n = pendingCountLocked();
    gLastResult = n ? "pending queue restored" : "ready";
    unlockApi();
  }
}

void apiupload_queue_final() {
  if (!settings.apiUploadEnabled) {
    gLastResult = "upload disabled; race saved locally";
    return;
  }

  settings.apiRunCounter++;
  if (!settings.apiRunCounter) settings.apiRunCounter = 1;
  const uint32_t run = settings.apiRunCounter;

  if (!settings_save()) {
    gLastResult = "warning: run counter save failed";
  }

  DynamicJsonDocument doc(4096);
  doc["unit"] = settings.apiUnitNumber;
  doc["eventId"] = settings.apiEventId;
  doc["run"] = run;
  doc["status"] = "final";
  doc["rev"] = 1;
  doc["fw"] = settings.version;
  doc["finishedAt"] = nullptr;

  JsonObject lanes = doc.createNestedObject("lanes");
  addLane(lanes.createNestedObject("left"), LEFT_LANE);
  addLane(lanes.createNestedObject("right"), RIGHT_LANE);

  if (!lockApi()) {
    gLastResult = "ERROR: API queue busy";
    return;
  }

  char path[32];
  snprintf(path, sizeof(path), "/apiq_%lu.json", (unsigned long)run);

  File f = LittleFS.open(path, "w");
  if (!f || serializeJson(doc, f) == 0) {
    if (f) f.close();
    gLastResult = "ERROR: API queue write failed";
    unlockApi();
    return;
  }

  f.close();
  gLastResult = "queued run " + String(run);
  // Give the local tablet UI first shot at the final race state before TLS starts.
  gNextAttemptMs = millis() + AFTER_RACE_DELAY_MS;
  unlockApi();
}

void apiupload_tick() {
  if (!settings.apiUploadEnabled) return;
  if (!settings.apiKey.length()) return;
  if (WiFi.status() != WL_CONNECTED) return;

  // Never start a TLS transaction while a race is actively timing.
  if (race.state != RS_IDLE && race.state != RS_ENDED) return;

  const uint32_t now = millis();
  if (gNextAttemptMs && (int32_t)(now - gNextAttemptMs) < 0) return;
  gNextAttemptMs = now + RETRY_MS;

  String path;
  String payload;

  if (!lockApi()) return;
  path = firstPendingPathLocked();
  if (path.length()) {
    File f = LittleFS.open(path, "r");
    if (f) {
      payload = f.readString();
      f.close();
    }
  }
  unlockApi();

  if (!path.length()) return;
  if (!payload.length()) {
    gLastResult = "ERROR: queued file read failed";
    return;
  }

  String host;
  String urlPath;
  if (!parseHttpsUrl(settings.apiUrl, host, urlPath)) {
    gLastResult = "ERROR: API URL must use https";
    return;
  }

  WiFiClientSecure client;
  client.setInsecure();
  client.setTimeout(5000);

  gLastResult = "uploading";
  if (!client.connect(host.c_str(), 443)) {
    gLastResult = "upload pending: connect failed";
    return;
  }

  client.print("POST ");
  client.print(urlPath);
  client.print(" HTTP/1.1\r\nHost: ");
  client.print(host);
  client.print("\r\nContent-Type: application/json\r\nX-API-Key: ");
  client.print(settings.apiKey);
  client.print("\r\nX-Device-Id: ");
  client.print(DEVICE_HEADER);
  client.print("\r\nConnection: close\r\nContent-Length: ");
  client.print(payload.length());
  client.print("\r\n\r\n");
  client.print(payload);

  const String statusLine = client.readStringUntil('\n');
  client.stop();

  const int firstSpace = statusLine.indexOf(' ');
  const int code = (firstSpace >= 0) ? statusLine.substring(firstSpace + 1).toInt() : 0;

  if (code < 200 || code >= 300) {
    gLastResult = "upload pending: HTTP " + String(code);
    return;
  }

  if (!lockApi()) {
    gLastResult = "Cloudflare accepted; queue delete delayed";
    return;
  }

  const bool removed = LittleFS.remove(path);
  const uint16_t remaining = pendingCountLocked();
  unlockApi();

  if (!removed) {
    gLastResult = "Cloudflare accepted; queue delete failed";
    return;
  }

  gLastResult = "uploaded; " + String(remaining) + " pending";
  gNextAttemptMs = millis() + (remaining ? NEXT_ITEM_MS : RETRY_MS);
}

String apiupload_status_json() {
  StaticJsonDocument<768> d;

  d["enabled"] = settings.apiUploadEnabled;
  d["unit"] = settings.apiUnitNumber;
  d["deviceHeader"] = DEVICE_HEADER;
  d["eventId"] = settings.apiEventId;
  d["transport"] = "direct";
  d["apiKeyConfigured"] = settings.apiKey.length() > 0;
  d["runCounter"] = settings.apiRunCounter;
  d["lastResult"] = gLastResult;

  if (lockApi()) {
    d["pending"] = pendingCountLocked();
    unlockApi();
  } else {
    d["pending"] = nullptr;
  }

  String out;
  serializeJson(d, out);
  return out;
}

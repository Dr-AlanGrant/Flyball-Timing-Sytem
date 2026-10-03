#include "ApiUpload.h"
#include "Settings.h"
#include "Timing.h"
#include "Lights.h"
#include "WebApi.h"

#include <ArduinoJson.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

static SemaphoreHandle_t gApiMutex = nullptr;
static String gLastResult = "not started";
static String gRemoteLastResult = "not started";
static String gLastCommandResult = "none";
static volatile uint32_t gNextAttemptMs = 0;
static volatile uint32_t gNextRemotePollMs = 0;

static const uint32_t RETRY_MS = 15000;
static const uint32_t NEXT_ITEM_MS = 250;
static const uint32_t AFTER_RACE_DELAY_MS = 750;
static const uint32_t REMOTE_POLL_OK_MS = 2000;
static const uint32_t REMOTE_POLL_FAIL_MS = 10000;
static const char* REMOTE_POLL_PATH = "/api/device/poll";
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

static bool laneHasFault(LaneId id) {
  const LaneData& L = race.lanes[id];
  for (uint8_t i = 0; i < L.nextDogToStart; ++i) {
    if (L.dogFaults[i]) return true;
  }
  return false;
}

static void addLiveLane(JsonObject out, LaneId id, bool ready) {
  const LaneData& L = race.lanes[id];
  out["ready"] = ready;
  out["count"] = L.finishedCount;
  out["fault"] = laneHasFault(id);

  if (L.nextDogToStart > 0) out["start"] = L.startTimeSec;
  else out["start"] = nullptr;

  if (L.finishedCount > 0) out["total"] = get_total_time(id);
  else out["total"] = nullptr;
}

static String executeRemoteCommand(const String& command) {
  if (command == "start") {
    if (race.state != RS_IDLE) return "rejected:not_idle";
    if (!(settings.singleLaneTest || lights_is_fully_aligned())) return "rejected:not_ready";

    // Same order used by the local web/button controls.
    lights_start_sequence();
    timing_start();
    ws_broadcast_live();
    return "accepted";
  }

  if (command == "end") {
    if (race.state == RS_IDLE || race.state == RS_ENDED) return "rejected:not_running";

    timing_end();
    if (race.state != RS_ENDED) return "rejected:end_lockout";
    return "accepted";
  }

  if (command == "reset") {
    if (race.state != RS_ENDED) return "rejected:not_ended";

    timing_reset_current();
    lights_stop();
    ws_broadcast_live();
    return "accepted";
  }

  return "rejected:unknown_command";
}

static bool remotePoll() {
  String host;
  String ignoredPath;
  if (!parseHttpsUrl(settings.apiUrl, host, ignoredPath)) {
    gRemoteLastResult = "bad API URL";
    return false;
  }

  DynamicJsonDocument doc(1536);
  doc["unit"] = settings.apiUnitNumber;
  doc["deviceId"] = settings.deviceId;
  doc["deviceName"] = settings.deviceName;
  doc["eventId"] = settings.apiEventId;
  doc["fw"] = settings.version;
  doc["state"] = (int)race.state;
  doc["winner"] = (int)race.winner;
  doc["singleLaneTest"] = settings.singleLaneTest;
  doc["rssi"] = (int)WiFi.RSSI();
  doc["ssid"] = WiFi.SSID();

  const bool leftReady = lights_is_lane_aligned_left();
  const bool rightReady = lights_is_lane_aligned_right();
  JsonObject lanes = doc.createNestedObject("lanes");
  addLiveLane(lanes.createNestedObject("left"), LEFT_LANE, leftReady);
  addLiveLane(lanes.createNestedObject("right"), RIGHT_LANE, rightReady);

  if (lockApi()) {
    doc["pending"] = pendingCountLocked();
    unlockApi();
  } else {
    doc["pending"] = nullptr;
  }

  if (settings.apiLastCommandId > 0) {
    doc["ackCommandId"] = settings.apiLastCommandId;
    doc["ackResult"] = gLastCommandResult;
  }

  String payload;
  payload.reserve(768);
  serializeJson(doc, payload);

  WiFiClientSecure client;
  client.setInsecure();
  client.setTimeout(4000);

  if (!client.connect(host.c_str(), 443)) {
    gRemoteLastResult = "connect failed";
    return false;
  }

  client.print("POST ");
  client.print(REMOTE_POLL_PATH);
  client.print(" HTTP/1.1\r\nHost: ");
  client.print(host);
  client.print("\r\nContent-Type: application/json\r\nX-API-Key: ");
  client.print(settings.apiKey);
  client.print("\r\nX-Device-Id: ");
  client.print(settings.deviceId);
  client.print("\r\nConnection: close\r\nContent-Length: ");
  client.print(payload.length());
  client.print("\r\n\r\n");
  client.print(payload);

  const String statusLine = client.readStringUntil('\n');
  const int firstSpace = statusLine.indexOf(' ');
  const int code = (firstSpace >= 0) ? statusLine.substring(firstSpace + 1).toInt() : 0;

  uint32_t commandId = 0;
  String command;

  // Commands are returned in headers so the ESP32 does not need another HTTP
  // body parser or library just for remote control.
  while (client.connected() || client.available()) {
    String line = client.readStringUntil('\n');
    line.trim();
    if (!line.length()) break;

    if (line.startsWith("X-Command-Id:")) {
      String v = line.substring(13);
      v.trim();
      commandId = (uint32_t)v.toInt();
    } else if (line.startsWith("X-Command:")) {
      command = line.substring(10);
      command.trim();
      command.toLowerCase();
    }
  }
  client.stop();

  if (code < 200 || code >= 300) {
    gRemoteLastResult = "HTTP " + String(code);
    return false;
  }

  gRemoteLastResult = "online";

  if (commandId > settings.apiLastCommandId && command.length()) {
    gLastCommandResult = executeRemoteCommand(command);
    settings.apiLastCommandId = commandId;

    // Remote commands are rare; persisting this ID prevents a delivered command
    // from being executed again after a reboot if its acknowledgement was lost.
    if (!settings_save()) {
      gRemoteLastResult = "online; command ID save failed";
    }

    Serial.printf("[Remote] command %lu '%s' -> %s\n",
                  (unsigned long)commandId,
                  command.c_str(),
                  gLastCommandResult.c_str());
  }

  return true;
}

void apiupload_begin() {
  LittleFS.begin();
  if (!gApiMutex) gApiMutex = xSemaphoreCreateMutex();

  gLastCommandResult = settings.apiLastCommandId ? "already_processed" : "none";
  gRemoteLastResult = "ready";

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

  const uint32_t now = millis();

  // Remote control stays intentionally simple: one outbound HTTPS poll carries
  // live state and can return at most one command. A failed network backs off
  // to 10 seconds so bad venue Wi-Fi cannot thrash the ESP32.
  if (!gNextRemotePollMs || (int32_t)(now - gNextRemotePollMs) >= 0) {
    const bool ok = remotePoll();
    gNextRemotePollMs = millis() + (ok ? REMOTE_POLL_OK_MS : REMOTE_POLL_FAIL_MS);
  }

  // Final-result uploads remain forbidden while timing is active. Remote polling
  // above is low-priority Core-0 work and never performs timing calculations.
  if (race.state != RS_IDLE && race.state != RS_ENDED) return;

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
  d["remote"] = gRemoteLastResult;
  d["lastCommandId"] = settings.apiLastCommandId;
  d["lastCommandResult"] = gLastCommandResult;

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

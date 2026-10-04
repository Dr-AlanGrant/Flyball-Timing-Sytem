#include "ApiUpload.h"
#include "Settings.h"
#include "Timing.h"
#include "Lights.h"
#include "WebApi.h"

#include <ArduinoJson.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <WebSocketsClient.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

static SemaphoreHandle_t gApiMutex = nullptr;
static String gLastResult = "not started";
static String gRemoteLastResult = "not started";
static String gLastCommandResult = "none";
static volatile uint32_t gNextAttemptMs = 0;
static volatile uint32_t gNextRemotePollMs = 0;

// Upload/TLS health telemetry. These are intentionally simple scalars so the
// local status endpoint can still report what happened if the network task is
// unhealthy.
static volatile uint32_t gUploadHeartbeatMs = 0;
static volatile uint32_t gLastTlsMs = 0;
static volatile int32_t  gLastTlsError = 0;
static volatile uint32_t gConsecutiveTlsFailures = 0;
static volatile uint32_t gTotalTlsFailures = 0;
static volatile uint32_t gLastReconnectAttemptMs = 0;
static volatile uint32_t gStaDisconnectedSinceMs = 0;
static volatile uint32_t gUplinkReconnects = 0;
static volatile UBaseType_t gUploadStackHighWater = 0;

// Primary cloud-control transport: one persistent outbound WSS connection.
// The existing HTTPS poll remains as a fallback if the socket is unavailable.
static WebSocketsClient gRemoteWs;
static bool gRemoteWsStarted = false;
static volatile bool gRemoteWsConnected = false;
static volatile uint32_t gRemoteWsConnectedAtMs = 0;
static volatile uint32_t gRemoteWsCommands = 0;
static volatile uint32_t gNextRemoteStateMs = 0;
static String gRemoteWsHeaders;

static const uint32_t RETRY_MS = 15000;
static const uint32_t NEXT_ITEM_MS = 250;
static const uint32_t AFTER_RACE_DELAY_MS = 750;
static const uint32_t REMOTE_POLL_OK_MS = 2000;
static const uint32_t REMOTE_POLL_FAIL_MS = 10000;
static const uint32_t REMOTE_SOCKET_RECONNECT_MS = 3000;
static const uint32_t REMOTE_STATE_IDLE_MS = 2000;
static const uint32_t REMOTE_STATE_ACTIVE_MS = 250;

// WiFiClientSecure defaults to a very long TLS handshake timeout. Bound both
// the TCP connect and TLS handshake so a bad socket cannot pin taskUpload for
// minutes and block both remote control and queued race uploads.
static const uint32_t TLS_CONNECT_TIMEOUT_MS = 5000;
static const uint32_t TLS_HANDSHAKE_TIMEOUT_SEC = 8;

// Recovery is deliberately conservative: only rejoin the uplink while timing
// is idle/ended, never during COUNTDOWN/GREEN/RUNNING.
static const uint32_t TLS_FAILURES_BEFORE_RECONNECT = 3;
static const uint32_t STA_DISCONNECT_GRACE_MS = 5000;
static const uint32_t STA_RECONNECT_RETRY_MS = 15000;
static const char* REMOTE_POLL_PATH = "/api/device/poll";
static const char* REMOTE_SOCKET_PATH = "/api/device/socket";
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

static bool networkRecoverySafe() {
  return race.state == RS_IDLE || race.state == RS_ENDED;
}

static void noteTlsConnect(WiFiClientSecure& client, bool ok, uint32_t elapsedMs) {
  gLastTlsMs = elapsedMs;
  if (ok) {
    gLastTlsError = 0;
    gConsecutiveTlsFailures = 0;
    return;
  }

  char err[96] = {0};
  gLastTlsError = (int32_t)client.lastError(err, sizeof(err));
  gConsecutiveTlsFailures++;
  gTotalTlsFailures++;
}

static void forceUplinkReconnectIfSafe() {
  if (!networkRecoverySafe()) return;
  if (gConsecutiveTlsFailures < TLS_FAILURES_BEFORE_RECONNECT) return;

  const uint32_t now = millis();
  if (gLastReconnectAttemptMs &&
      (int32_t)(now - gLastReconnectAttemptMs) < (int32_t)STA_RECONNECT_RETRY_MS) {
    return;
  }

  gLastReconnectAttemptMs = now;
  gUplinkReconnects++;
  gConsecutiveTlsFailures = 0;

  Serial.println("[Remote] repeated TLS failures; cycling STA uplink");
  // Keep the tree SoftAP alive. Do not erase the saved station credentials.
  WiFi.disconnect(/*wifioff=*/false, /*eraseap=*/false);
  delay(100);
  WiFi.reconnect();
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
}

static void buildRemoteState(DynamicJsonDocument& doc, bool socketMessage) {
  if (socketMessage) doc["type"] = "state";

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

static void remoteSocketSendAck(uint32_t commandId, const String& result) {
  if (!gRemoteWsConnected || !gRemoteWs.isConnected()) return;

  StaticJsonDocument<256> doc;
  doc["type"] = "ack";
  doc["id"] = commandId;
  doc["result"] = result;

  String out;
  serializeJson(doc, out);
  gRemoteWs.sendTXT(out);
}

static void remoteSocketSendState() {
  if (!gRemoteWsConnected || !gRemoteWs.isConnected()) return;

  DynamicJsonDocument doc(3072);
  buildRemoteState(doc, true);

  String out;
  out.reserve(1536);
  serializeJson(doc, out);
  gRemoteWs.sendTXT(out);
}

static void remoteSocketEvent(WStype_t type, uint8_t* payload, size_t length) {
  switch (type) {
    case WStype_CONNECTED:
      gRemoteWsConnected = true;
      gRemoteWsConnectedAtMs = millis();
      gConsecutiveTlsFailures = 0;
      gRemoteLastResult = "socket online";
      gNextRemoteStateMs = 0;
      Serial.println("[Remote] Cloudflare WebSocket connected");
      remoteSocketSendState();
      break;

    case WStype_DISCONNECTED:
      if (gRemoteWsConnected) {
        Serial.println("[Remote] Cloudflare WebSocket disconnected; poll fallback active");
      }
      gRemoteWsConnected = false;
      gRemoteLastResult = "socket disconnected; poll fallback";
      break;

    case WStype_TEXT: {
      StaticJsonDocument<384> doc;
      const DeserializationError err = deserializeJson(doc, payload, length);
      if (err) {
        Serial.printf("[Remote] bad WebSocket JSON: %s\n", err.c_str());
        return;
      }

      const String msgType = doc["type"] | "";
      if (msgType != "command") return;

      const uint32_t commandId = doc["id"] | 0U;
      String command = doc["command"] | "";
      command.trim();
      command.toLowerCase();
      if (!commandId || !command.length()) return;

      String result;
      if (commandId <= settings.apiLastCommandId) {
        result = "already_processed";
      } else {
        result = executeRemoteCommand(command);
        settings.apiLastCommandId = commandId;
        gLastCommandResult = result;
        gRemoteWsCommands++;

        if (!settings_save()) {
          gRemoteLastResult = "socket online; command ID save failed";
        }

        Serial.printf("[Remote] PUSH command %lu '%s' -> %s\n",
                      (unsigned long)commandId,
                      command.c_str(),
                      result.c_str());
      }

      remoteSocketSendAck(commandId, result);
      remoteSocketSendState();
      break;
    }

    default:
      break;
  }
}

static bool remoteSocketStart() {
  if (gRemoteWsStarted) return true;

  String host;
  String ignoredPath;
  if (!parseHttpsUrl(settings.apiUrl, host, ignoredPath)) {
    gRemoteLastResult = "bad API URL";
    return false;
  }

  String path = String(REMOTE_SOCKET_PATH) + "?deviceId=" + settings.deviceId;
  gRemoteWsHeaders = "X-API-Key: " + settings.apiKey + "\r\nX-Device-Id: " + settings.deviceId;

  // Empty subprotocol: Cloudflare does not need a Sec-WebSocket-Protocol value.
  // No fingerprint/CA is supplied, matching the existing HTTPS sender's
  // intentionally-insecure certificate mode.
  gRemoteWs.beginSSL(host.c_str(), 443, path.c_str(), nullptr, "");
  gRemoteWs.setExtraHeaders(gRemoteWsHeaders.c_str());
  gRemoteWs.onEvent(remoteSocketEvent);
  gRemoteWs.setReconnectInterval(REMOTE_SOCKET_RECONNECT_MS);

  gRemoteWsStarted = true;
  gRemoteLastResult = "socket connecting";
  return true;
}

static bool remotePoll() {
  String host;
  String ignoredPath;
  if (!parseHttpsUrl(settings.apiUrl, host, ignoredPath)) {
    gRemoteLastResult = "bad API URL";
    return false;
  }

  DynamicJsonDocument doc(3072);
  buildRemoteState(doc, false);

  String payload;
  payload.reserve(1536);
  serializeJson(doc, payload);

  WiFiClientSecure client;
  client.setInsecure();
  client.setTimeout(4000);
  client.setHandshakeTimeout(TLS_HANDSHAKE_TIMEOUT_SEC);

  const uint32_t tlsStart = millis();
  const bool connected = client.connect(host.c_str(), 443, (int32_t)TLS_CONNECT_TIMEOUT_MS);
  noteTlsConnect(client, connected, millis() - tlsStart);

  if (!connected) {
    gRemoteLastResult = "connect failed";
    forceUplinkReconnectIfSafe();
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

  gRemoteLastResult = "poll fallback online";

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
  const uint32_t now = millis();
  gUploadHeartbeatMs = now;
  gUploadStackHighWater = uxTaskGetStackHighWaterMark(nullptr);

  if (!settings.apiUploadEnabled) return;
  if (!settings.apiKey.length()) return;

  if (WiFi.status() != WL_CONNECTED) {
    if (!gStaDisconnectedSinceMs) gStaDisconnectedSinceMs = now;

    // ESP32 auto-reconnect handles the normal case. This is a fallback if the
    // STA remains down, and it is never attempted during an active race.
    if (networkRecoverySafe() &&
        (int32_t)(now - gStaDisconnectedSinceMs) >= (int32_t)STA_DISCONNECT_GRACE_MS &&
        (!gLastReconnectAttemptMs ||
         (int32_t)(now - gLastReconnectAttemptMs) >= (int32_t)STA_RECONNECT_RETRY_MS)) {
      gLastReconnectAttemptMs = now;
      gUplinkReconnects++;
      Serial.println("[Remote] STA still disconnected; requesting reconnect");
      WiFi.reconnect();
    }
    return;
  }

  gStaDisconnectedSinceMs = 0;

  // Primary remote-control path: a single persistent outbound WSS connection.
  // This removes the old 0-2 second command wait and avoids a fresh TLS
  // handshake every two seconds. The HTTPS poll remains a safe fallback.
  (void)remoteSocketStart();
  if (gRemoteWsStarted) gRemoteWs.loop();

  if (gRemoteWsConnected && gRemoteWs.isConnected()) {
    const uint32_t stateInterval =
      (race.state == RS_IDLE || race.state == RS_ENDED)
        ? REMOTE_STATE_IDLE_MS
        : REMOTE_STATE_ACTIVE_MS;

    if (!gNextRemoteStateMs || (int32_t)(now - gNextRemoteStateMs) >= 0) {
      remoteSocketSendState();
      gNextRemoteStateMs = millis() + stateInterval;
    }
  } else if (!gNextRemotePollMs || (int32_t)(now - gNextRemotePollMs) >= 0) {
    const bool ok = remotePoll();
    gNextRemotePollMs = millis() + (ok ? REMOTE_POLL_OK_MS : REMOTE_POLL_FAIL_MS);
  }

  // Final-result uploads remain forbidden while timing is active. All cloud
  // networking above remains low-priority Core-0 work and never calculates time.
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
  client.setHandshakeTimeout(TLS_HANDSHAKE_TIMEOUT_SEC);

  gLastResult = "uploading";
  const uint32_t tlsStart = millis();
  const bool connected = client.connect(host.c_str(), 443, (int32_t)TLS_CONNECT_TIMEOUT_MS);
  noteTlsConnect(client, connected, millis() - tlsStart);

  if (!connected) {
    gLastResult = "upload pending: connect failed";
    forceUplinkReconnectIfSafe();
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
  StaticJsonDocument<1024> d;

  const uint32_t now = millis();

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
  d["remoteTransport"] = gRemoteWsConnected ? "websocket" : "poll-fallback";
  d["socketConnected"] = gRemoteWsConnected;
  d["socketConnectedForMs"] =
    (gRemoteWsConnected && gRemoteWsConnectedAtMs)
      ? (uint32_t)(now - gRemoteWsConnectedAtMs)
      : 0;
  d["socketCommands"] = gRemoteWsCommands;

  // Diagnostics for the Cloudflare/TLS failure seen in the field.
  d["uptimeMs"] = now;
  d["freeHeap"] = ESP.getFreeHeap();
  d["minFreeHeap"] = ESP.getMinFreeHeap();
  if (gUploadHeartbeatMs) d["uploadHeartbeatAgeMs"] = (uint32_t)(now - gUploadHeartbeatMs);
  else d["uploadHeartbeatAgeMs"] = nullptr;
  d["uploadStackHwmBytes"] = (uint32_t)gUploadStackHighWater;
  d["lastTlsMs"] = gLastTlsMs;
  d["lastTlsError"] = gLastTlsError;
  d["tlsFailuresConsecutive"] = gConsecutiveTlsFailures;
  d["tlsFailuresTotal"] = gTotalTlsFailures;
  d["uplinkReconnects"] = gUplinkReconnects;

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

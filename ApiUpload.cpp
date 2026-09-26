#include "ApiUpload.h"
#include "Settings.h"
#include "Timing.h"

#include <ArduinoJson.h>
#include <LittleFS.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

static SemaphoreHandle_t gApiMutex = nullptr;
static String gLastResult = "not started";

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

  // Structured fault list uses 1-based dog numbers. Dog 1 is a false/early
  // start relative to green; dog 2+ faults are early passes.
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

  // Persist the run counter first so a reboot cannot reuse a run ID.
  if (!settings_save()) {
    gLastResult = "warning: run counter save failed";
  }

  DynamicJsonDocument doc(4096);
  doc["unit"] = settings.apiUnitNumber;
  doc["eventId"] = settings.apiEventId;  // blank means browser fills local date
  doc["run"] = run;
  doc["status"] = "final";
  doc["rev"] = 1;
  doc["fw"] = settings.version;
  doc["finishedAt"] = nullptr;           // browser fills ISO time before upload
  doc["_queuedAtMs"] = (uint32_t)millis();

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
  unlockApi();
}

String apiupload_pending_json() {
  DynamicJsonDocument out(4608);

  if (!lockApi()) {
    out["ok"] = false;
    out["error"] = "queue busy";
    String s; serializeJson(out, s); return s;
  }

  const uint16_t count = pendingCountLocked();
  out["ok"] = true;
  out["pending"] = count;

  if (count > 0) {
    const String path = firstPendingPathLocked();
    File f = LittleFS.open(path, "r");
    if (f) {
      DynamicJsonDocument item(4096);
      DeserializationError e = deserializeJson(item, f);
      f.close();
      if (!e) out["item"].set(item.as<JsonVariantConst>());
      else {
        out["ok"] = false;
        out["error"] = "queued JSON invalid";
      }
    } else {
      out["ok"] = false;
      out["error"] = "queued file open failed";
    }
  }

  unlockApi();

  String s;
  s.reserve(1400);
  serializeJson(out, s);
  return s;
}

bool apiupload_ack(uint32_t run) {
  if (!run) return false;
  if (!lockApi()) return false;

  char path[32];
  snprintf(path, sizeof(path), "/apiq_%lu.json", (unsigned long)run);

  const bool existed = LittleFS.exists(path);
  const bool removed = existed && LittleFS.remove(path);

  if (removed) gLastResult = "browser uploaded run " + String(run);
  else if (!existed) gLastResult = "ACK ignored: run not queued";
  else gLastResult = "ERROR: queue ACK delete failed";

  unlockApi();
  return removed;
}

String apiupload_status_json() {
  StaticJsonDocument<768> d;

  d["enabled"] = settings.apiUploadEnabled;
  d["unit"] = settings.apiUnitNumber;
  d["deviceHeader"] = "Light Tree Pero";
  d["eventId"] = settings.apiEventId;
  d["transport"] = "browser";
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

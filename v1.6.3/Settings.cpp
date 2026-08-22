#include "Settings.h"
#include "Config.h"
#include <Arduino.h>
#include <ArduinoJson.h>
#include <LittleFS.h>

Settings settings;

static inline void makeChipId6(char out6[7]) {
  uint64_t mac = ESP.getEfuseMac();
  uint32_t shortid = (uint32_t)(mac & 0xFFFFFFULL);
  snprintf(out6, 7, "%06X", shortid);
}

static inline String deviceId12() {
  uint64_t mac = ESP.getEfuseMac();
  char id[13];
  snprintf(id, sizeof(id), "%012llX", (unsigned long long)mac);
  return String(id);
}

static void load_defaults() {
  settings.version       = "1.6.3";
  settings.deviceId      = deviceId12();
  settings.deviceName    = "Flyball Timer";

  settings.powerMa       = 2500;
  settings.brightness    = 96;
  settings.litPanelsPerLane = 2;

  settings.laneLeftName  = "Left";
  settings.laneRightName = "Right";

  settings.maxDogs       = 10;
  settings.debounceStart = 150;
  settings.debounceEarly = 150;
  settings.debounceBtn   = 80;

  settings.wifiCount = 0;
  settings.uplink.ssid = "";
  settings.uplink.pass = "";

  settings.apSsid        = DEF_AP_SSID;
  settings.apPass        = DEF_AP_PASS;

  settings.webhook.url    = "";
  settings.webhook.bearer = "";

  settings.singleLaneTest = false;
}

static inline int clampi(int v, int lo, int hi){ if (v<lo) return lo; if (v>hi) return hi; return v; }

String settings_as_json() {
  StaticJsonDocument<3072> doc;
  doc["version"]         = settings.version;
  doc["deviceId"]        = settings.deviceId;
  doc["deviceName"]      = settings.deviceName;

  doc["powerMa"]         = settings.powerMa;
  doc["brightness"]      = settings.brightness;
  doc["litPanelsPerLane"]= settings.litPanelsPerLane;

  doc["laneLeftName"]    = settings.laneLeftName;
  doc["laneRightName"]   = settings.laneRightName;

  doc["maxDogs"]         = settings.maxDogs;
  doc["debounceStart"]   = settings.debounceStart;
  doc["debounceEarly"]   = settings.debounceEarly;
  doc["debounceBtn"]     = settings.debounceBtn;
  doc["singleLaneTest"]  = settings.singleLaneTest;

  JsonArray W = doc.createNestedArray("wifi");
  for (uint8_t i=0;i<settings.wifiCount;i++) {
    JsonObject o = W.createNestedObject();
    o["ssid"] = settings.wifi[i].ssid;
    o["pass"] = settings.wifi[i].pass;
  }

  JsonObject U = doc.createNestedObject("uplink");
  U["ssid"] = settings.uplink.ssid;
  U["pass"] = settings.uplink.pass;

  JsonObject WH = doc.createNestedObject("webhook");
  WH["url"]    = settings.webhook.url;
  WH["bearer"] = settings.webhook.bearer;

  doc["apSsid"] = settings.apSsid;
  doc["apPass"] = settings.apPass;

  String out; serializeJson(doc, out);
  return out;
}

static void wifi_list_clear() {
  for (uint8_t i=0;i<MAX_WIFI_SAVED;i++) { settings.wifi[i].ssid=""; settings.wifi[i].pass=""; }
  settings.wifiCount = 0;
}

static void wifi_list_add(const String& ssid, const String& pass) {
  if (!ssid.length()) return;
  for (uint8_t i=0;i<settings.wifiCount;i++) {
    if (settings.wifi[i].ssid == ssid) {
      settings.wifi[i].pass = pass;
      return;
    }
  }
  if (settings.wifiCount < MAX_WIFI_SAVED) {
    settings.wifi[settings.wifiCount].ssid = ssid;
    settings.wifi[settings.wifiCount].pass = pass;
    settings.wifiCount++;
  }
}

bool settings_from_json(const String& s) {
  StaticJsonDocument<3072> doc;
  auto err = deserializeJson(doc, s);
  if (err) return false;

  if (doc.containsKey("deviceName"))        settings.deviceName    = (const char*)doc["deviceName"];

  if (doc.containsKey("powerMa"))           settings.powerMa       = clampi(doc["powerMa"].as<int>(), 500, 3000);
  if (doc.containsKey("brightness"))        settings.brightness    = clampi(doc["brightness"].as<int>(), 1, 255);
  if (doc.containsKey("litPanelsPerLane"))  settings.litPanelsPerLane = clampi(doc["litPanelsPerLane"].as<int>(), 1, 4);

  if (doc.containsKey("laneLeftName"))      settings.laneLeftName  = (const char*)doc["laneLeftName"];
  if (doc.containsKey("laneRightName"))     settings.laneRightName = (const char*)doc["laneRightName"];

  if (doc.containsKey("maxDogs"))           settings.maxDogs       = clampi(doc["maxDogs"].as<int>(), 1, DEF_MAX_DOGS);
  if (doc.containsKey("debounceStart"))     settings.debounceStart = clampi(doc["debounceStart"].as<int>(), 0, 2000);
  if (doc.containsKey("debounceEarly"))     settings.debounceEarly = clampi(doc["debounceEarly"].as<int>(), 0, 2000);
  if (doc.containsKey("debounceBtn"))       settings.debounceBtn   = clampi(doc["debounceBtn"].as<int>(), 0, 2000);

  if (doc.containsKey("singleLaneTest"))    settings.singleLaneTest = doc["singleLaneTest"].as<bool>();

  if (doc.containsKey("wifi")) {
    wifi_list_clear();
    JsonArray A = doc["wifi"].as<JsonArray>();
    for (JsonVariant v : A) {
      String ssid = v["ssid"] | "";
      String pass = v["pass"] | "";
      wifi_list_add(ssid, pass);
    }
  }

  if (doc.containsKey("uplink")) {
    JsonObject U = doc["uplink"].as<JsonObject>();
    if (U.containsKey("ssid")) settings.uplink.ssid = (const char*)U["ssid"];
    if (U.containsKey("pass")) settings.uplink.pass = (const char*)U["pass"];
    if (settings.uplink.ssid.length()) {
      wifi_list_add(settings.uplink.ssid, settings.uplink.pass);
    }
  }

  if (doc.containsKey("webhook")) {
    JsonObject W = doc["webhook"].as<JsonObject>();
    if (W.containsKey("url"))    settings.webhook.url    = (const char*)W["url"];
    if (W.containsKey("bearer")) settings.webhook.bearer = (const char*)W["bearer"];
  }

  if (doc.containsKey("apSsid")) settings.apSsid = (const char*)doc["apSsid"];
  if (doc.containsKey("apPass")) settings.apPass = (const char*)doc["apPass"];

  return true;
}

static const char* kSettingsPath = "/settings.json";

bool settings_save() {
  if (!LittleFS.begin()) return false;
  File f = LittleFS.open(kSettingsPath, "w");
  if (!f) return false;
  f.print(settings_as_json());
  f.close();
  return true;
}

void settings_begin() {
  if (!LittleFS.begin()) {
    load_defaults();
    bool touched = false;
    if (!settings.apSsid.length()) {
      char chip[7]; makeChipId6(chip);
      settings.apSsid = String(DEF_AP_SSID) + "-" + chip;
      touched = true;
    }
    if (!settings.apPass.length()) {
      settings.apPass = String(DEF_AP_PASS);
      touched = true;
    }
    if (touched) settings_save();
    return;
  }

  if (!LittleFS.exists(kSettingsPath)) {
    load_defaults();
    char chip[7]; makeChipId6(chip);
    if (!settings.apSsid.length()) settings.apSsid = String(DEF_AP_SSID) + "-" + chip;
    if (!settings.apPass.length()) settings.apPass = String(DEF_AP_PASS);
    settings_save();
    return;
  }

  File f = LittleFS.open(kSettingsPath, "r");
  if (!f) { load_defaults(); return; }

  String json = f.readString();
  f.close();

  load_defaults();
  settings_from_json(json);

  bool touched = false;

  if (!settings.deviceId.length()) {
    settings.deviceId = deviceId12();
    touched = true;
  }

  if (!settings.apSsid.length()) {
    char chip[7]; makeChipId6(chip);
    settings.apSsid = String(DEF_AP_SSID) + "-" + chip;
    touched = true;
  }
  if (!settings.apPass.length()) {
    settings.apPass = String(DEF_AP_PASS);
    touched = true;
  }

  settings.powerMa         = clampi(settings.powerMa, 500, 3000);
  settings.brightness      = clampi(settings.brightness, 1, 255);
  settings.litPanelsPerLane= clampi(settings.litPanelsPerLane, 1, 4);
  settings.maxDogs         = clampi(settings.maxDogs, 1, DEF_MAX_DOGS);

  if (settings.wifiCount > MAX_WIFI_SAVED) settings.wifiCount = MAX_WIFI_SAVED;

  if (touched) settings_save();
}

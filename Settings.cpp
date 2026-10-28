#include "Settings.h"
#include "Config.h"        // DEF_AP_SSID / DEF_AP_PASS
#include <Arduino.h>
#include <ArduinoJson.h>
#include <LittleFS.h>

Settings settings;

// ===== ESP32 chip ID helpers =====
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

// ---- defaults ----
static void load_defaults() {
  settings.version       = "1.6.6-test4-sensor";
  settings.deviceId      = deviceId12();
  settings.deviceName    = "Flyball Timer";

  // LED/power
  settings.powerMa       = 2500;
  settings.brightness    = 96;

  // Labels
  settings.laneLeftName  = "Left";
  settings.laneRightName = "Right";

  // Timing / debounce
  settings.maxDogs       = 10;
  settings.debounceStart = DEF_DEBOUNCE_MS_START;
  settings.debounceEarly = DEF_DEBOUNCE_MS_EARLY;
  settings.debounceBtn   = DEF_DEBOUNCE_MS_BTN;

  // ===== Wi-Fi list (empty by default) =====
  settings.wifiCount = 0;

  // Back-compat uplink (may be used by old UIs; migrated into list)
  settings.uplink.ssid = "";
  settings.uplink.pass = "";

  // AP defaults
  settings.apSsid        = DEF_AP_SSID;
  settings.apPass        = DEF_AP_PASS;

  // Cloudflare final-result API
  settings.apiUnitNumber    = 1;
  settings.apiEventId       = "";
  settings.apiUrl           = "https://flyball-timing-api.flyball-timing-api.workers.dev/api/data";
  settings.apiKey           = "";
  settings.apiUploadEnabled = false;
  settings.apiRunCounter    = 0;
  settings.apiLastCommandId = 0;

  // Testing
  settings.singleLaneTest = false;
}

static inline int clampi(int v, int lo, int hi){ if (v < lo) return lo; if (v > hi) return hi; return v; }

// ---- JSON helpers ----
static String settings_json(bool includeSecrets) {
  StaticJsonDocument<4096> doc;
  doc["version"]         = settings.version;
  doc["deviceId"]        = settings.deviceId;
  doc["deviceName"]      = settings.deviceName;

  doc["powerMa"]         = settings.powerMa;
  doc["brightness"]      = settings.brightness;

  doc["laneLeftName"]    = settings.laneLeftName;
  doc["laneRightName"]   = settings.laneRightName;

  doc["maxDogs"]         = settings.maxDogs;
  doc["debounceStart"]   = settings.debounceStart;
  doc["debounceEarly"]   = settings.debounceEarly;
  doc["debounceBtn"]     = settings.debounceBtn;
  doc["singleLaneTest"]  = settings.singleLaneTest;

  doc["apiUnitNumber"]    = settings.apiUnitNumber;
  doc["apiEventId"]       = settings.apiEventId;
  doc["apiUrl"]           = settings.apiUrl;
  doc["apiKeyConfigured"] = settings.apiKey.length() > 0;
  if (includeSecrets) doc["apiKey"] = settings.apiKey;
  doc["apiUploadEnabled"] = settings.apiUploadEnabled;
  doc["apiRunCounter"]    = settings.apiRunCounter;
  doc["apiLastCommandId"] = settings.apiLastCommandId;

  // Saved Wi-Fi array
  JsonArray W = doc.createNestedArray("wifi");
  for (uint8_t i=0;i<settings.wifiCount;i++) {
    JsonObject o = W.createNestedObject();
    o["ssid"] = settings.wifi[i].ssid;
    o["pass"] = settings.wifi[i].pass;
  }

  // Back-compat (emit if present so old UIs still work)
  JsonObject U = doc.createNestedObject("uplink");
  U["ssid"] = settings.uplink.ssid;
  U["pass"] = settings.uplink.pass;

  doc["apSsid"] = settings.apSsid;
  doc["apPass"] = settings.apPass;

  String out; serializeJson(doc, out);
  return out;
}

String settings_as_json() {
  return settings_json(false);
}

static void wifi_list_clear() {
  for (uint8_t i=0;i<MAX_WIFI_SAVED;i++) { settings.wifi[i].ssid=""; settings.wifi[i].pass=""; }
  settings.wifiCount = 0;
}

static void wifi_list_add(const String& ssid, const String& pass) {
  if (!ssid.length()) return;
  // de-dupe by SSID
  for (uint8_t i=0;i<settings.wifiCount;i++) {
    if (settings.wifi[i].ssid == ssid) {
      settings.wifi[i].pass = pass; // update pass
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
  StaticJsonDocument<4096> doc;
  auto err = deserializeJson(doc, s);
  if (err) return false;

  if (doc.containsKey("deviceName"))        settings.deviceName    = (const char*)doc["deviceName"];

  if (doc.containsKey("powerMa"))           settings.powerMa       = clampi(doc["powerMa"].as<int>(), 500, 3000);
  if (doc.containsKey("brightness"))        settings.brightness    = clampi(doc["brightness"].as<int>(), 1, 255);

  if (doc.containsKey("laneLeftName"))      settings.laneLeftName  = (const char*)doc["laneLeftName"];
  if (doc.containsKey("laneRightName"))     settings.laneRightName = (const char*)doc["laneRightName"];

  if (doc.containsKey("maxDogs"))           settings.maxDogs       = clampi(doc["maxDogs"].as<int>(), 1, DEF_MAX_DOGS);
  if (doc.containsKey("debounceStart"))     settings.debounceStart = clampi(doc["debounceStart"].as<int>(), 0, 2000);
  if (doc.containsKey("debounceEarly"))     settings.debounceEarly = clampi(doc["debounceEarly"].as<int>(), 0, 2000);
  if (doc.containsKey("debounceBtn"))       settings.debounceBtn   = clampi(doc["debounceBtn"].as<int>(), 0, 2000);

  if (doc.containsKey("singleLaneTest"))    settings.singleLaneTest = doc["singleLaneTest"].as<bool>();

  if (doc.containsKey("apiUnitNumber"))    settings.apiUnitNumber    = clampi(doc["apiUnitNumber"].as<int>(), 1, 99);
  if (doc.containsKey("apiEventId"))       settings.apiEventId       = (const char*)doc["apiEventId"];
  if (doc.containsKey("apiUrl"))           settings.apiUrl           = (const char*)doc["apiUrl"];
  if (doc.containsKey("apiKey")) {
    String key = (const char*)doc["apiKey"];
    key.trim();
    if (key.length()) settings.apiKey = key;
  }
  if (doc.containsKey("apiUploadEnabled")) settings.apiUploadEnabled = doc["apiUploadEnabled"].as<bool>();
  if (doc.containsKey("apiRunCounter"))    settings.apiRunCounter    = doc["apiRunCounter"].as<uint32_t>();
  if (doc.containsKey("apiLastCommandId")) settings.apiLastCommandId = doc["apiLastCommandId"].as<uint32_t>();

  // New: wifi array
  if (doc.containsKey("wifi")) {
    wifi_list_clear();
    JsonArray A = doc["wifi"].as<JsonArray>();
    for (JsonVariant v : A) {
      String ssid = v["ssid"] | "";
      String pass = v["pass"] | "";
      wifi_list_add(ssid, pass);
    }
  }

  // Back-compat uplink (migrate into list too)
  if (doc.containsKey("uplink")) {
    JsonObject U = doc["uplink"].as<JsonObject>();
    if (U.containsKey("ssid")) settings.uplink.ssid = (const char*)U["ssid"];
    if (U.containsKey("pass")) settings.uplink.pass = (const char*)U["pass"];
    if (settings.uplink.ssid.length()) {
      wifi_list_add(settings.uplink.ssid, settings.uplink.pass);
    }
  }

  if (doc.containsKey("apSsid")) settings.apSsid = (const char*)doc["apSsid"];
  if (doc.containsKey("apPass")) settings.apPass = (const char*)doc["apPass"];

  return true;
}

// ---- storage on LittleFS ----
static const char* kSettingsPath = "/settings.json";

bool settings_save() {
  if (!LittleFS.begin()) return false;
  File f = LittleFS.open(kSettingsPath, "w");
  if (!f) return false;
  f.print(settings_json(true));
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
  settings.maxDogs         = clampi(settings.maxDogs, 1, DEF_MAX_DOGS);

  // Safety: bound wifiCount
  if (settings.wifiCount > MAX_WIFI_SAVED) settings.wifiCount = MAX_WIFI_SAVED;

  if (touched) settings_save();
}

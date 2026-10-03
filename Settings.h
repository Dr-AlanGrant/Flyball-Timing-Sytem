#ifndef SETTINGS_H
#define SETTINGS_H

#include <Arduino.h>

#define MAX_WIFI_SAVED 8

struct WifiCred {
  String ssid;
  String pass;
};

struct Settings {
  // Meta
  String version;
  String deviceId;
  String deviceName;

  // Power / LEDs
  int    powerMa;
  int    brightness;

  // Labels
  String laneLeftName;
  String laneRightName;

  // Timing / debounce
  uint8_t maxDogs;
  uint16_t debounceStart;
  uint16_t debounceEarly;
  uint16_t debounceBtn;

  // ===== New: saved Wi-Fi list =====
  uint8_t  wifiCount = 0;
  WifiCred wifi[MAX_WIFI_SAVED];

  // Back-compat (will migrate into wifi[] on load)
  struct {
    String ssid;
    String pass;
  } uplink;

  // AP config
  String apSsid;
  String apPass;

  // Cloudflare final-result API
  uint8_t  apiUnitNumber = 1;
  String   apiEventId;       // optional manual override; blank = server receive date
  String   apiUrl;
  String   apiKey;
  bool     apiUploadEnabled = false;
  uint32_t apiRunCounter = 0;
  uint32_t apiLastCommandId = 0;  // persisted duplicate protection for remote control

  // Testing flags
  bool singleLaneTest = false;
};

extern Settings settings;

// API
String settings_as_json();
bool   settings_from_json(const String& s);
bool   settings_save();
void   settings_begin();

#endif

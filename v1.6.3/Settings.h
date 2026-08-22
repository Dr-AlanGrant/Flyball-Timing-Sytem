#ifndef SETTINGS_H
#define SETTINGS_H

#include <Arduino.h>

#define MAX_WIFI_SAVED 8

struct WifiCred {
  String ssid;
  String pass;
};

struct Settings {
  String version;
  String deviceId;
  String deviceName;
  int powerMa;
  int brightness;
  int litPanelsPerLane;
  String laneLeftName;
  String laneRightName;
  uint8_t maxDogs;
  uint16_t debounceStart;
  uint16_t debounceEarly;
  uint16_t debounceBtn;
  uint8_t wifiCount = 0;
  WifiCred wifi[MAX_WIFI_SAVED];
  struct { String ssid; String pass; } uplink;
  String apSsid;
  String apPass;
  struct { String url; String bearer; } webhook;
  bool singleLaneTest = false;
};

extern Settings settings;
String settings_as_json();
bool settings_from_json(const String& s);
bool settings_save();
void settings_begin();

#endif

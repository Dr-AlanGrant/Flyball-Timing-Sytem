#include "Ota.h"
#include <WiFi.h>
#include <ArduinoOTA.h>

void ota_begin(const char* hostname, const char* password) {
  if (hostname && *hostname) ArduinoOTA.setHostname(hostname);
  else ArduinoOTA.setHostname("flyball");
  ArduinoOTA.setPort(3232);

  if (password && *password) {
    ArduinoOTA.setPassword(password);
  }

  ArduinoOTA.onStart([]() {
    const String type = (ArduinoOTA.getCommand() == U_FLASH) ? "sketch" : "filesystem";
    Serial.printf("[OTA] Start %s upload\n", type.c_str());
  });

  ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
    static unsigned long last = 0;
    unsigned long now = millis();
    if (now - last > 500) {
      const uint32_t pct = (progress * 100U) / (total ? total : 1U);
      Serial.printf("[OTA] %u%%\n", pct);
      last = now;
    }
  });

  ArduinoOTA.onEnd([]() {
    Serial.println("[OTA] End (rebooting)");
  });

  ArduinoOTA.onError([](ota_error_t error) {
    Serial.printf("[OTA] Error %u\n", error);
  });

  ArduinoOTA.begin();
  Serial.printf("[OTA] Ready (host=%s, port=%u, pwd=%s)\n",
                WiFi.getHostname(), 3232,
                (password && *password) ? "set" : "none");
}

void ota_tick() {
  ArduinoOTA.handle();
}

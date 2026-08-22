#include "Ota.h"
#include <WiFi.h>
#include <ArduinoOTA.h>

void ota_begin(const char* hostname, const char* password) {
  // ---- Hostname & port (espota defaults to 3232) ----
  if (hostname && *hostname) ArduinoOTA.setHostname(hostname);
  else                       ArduinoOTA.setHostname("flyball");
  ArduinoOTA.setPort(3232);

  // ---- Password (omit or pass nullptr for no password) ----
  if (password && *password) {
    ArduinoOTA.setPassword(password);
  }
  // Note: if you previously used a password and now removed it,
  // make sure this firmware (without setPassword) has been flashed (USB or OTA)
  // before testing no-password uploads.

  // ---- Logging hooks: clearly show FS vs SKETCH and progress ----
  ArduinoOTA.onStart([]() {
    const String type = (ArduinoOTA.getCommand() == U_FLASH) ? "sketch" : "filesystem";
    Serial.printf("[OTA] Start %s upload\n", type.c_str());
    // OPTIONAL: pause any heavy tasks here to avoid timeouts during OTA
    // e.g., stop LED animations or throttle other work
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
    // ArduinoOTA will auto-reboot after success.
  });

  ArduinoOTA.onError([](ota_error_t error) {
    // Common codes: 1=Auth failed, 2=Begin failed, 3=Connect failed, 4=Recv failed, 5=End failed
    Serial.printf("[OTA] Error %u\n", error);
  });

  ArduinoOTA.begin();
  Serial.printf("[OTA] Ready (host=%s, port=%u, pwd=%s)\n",
                WiFi.getHostname(), 3232,
                (password && *password) ? "set" : "none");
}

void ota_tick() {
  // Call this very frequently from loop(); avoid long blocking work elsewhere.
  ArduinoOTA.handle();
}

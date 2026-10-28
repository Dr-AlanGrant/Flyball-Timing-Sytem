#include <Arduino.h>
#include <LittleFS.h>
#include "Config.h"
#include "Settings.h"
#include "Lights.h"
#include "Timing.h"
#include "WebApi.h"
#include "Ota.h"
#include "UpdateWeb.h"
#include "ApiUpload.h"
#include "SensorTest.h"

// ---------- Button debounce state ----------
static uint8_t lastStartBtn = HIGH;
static uint8_t lastResetBtn = HIGH;
static unsigned long lastStartBtnTime = 0; // Separate debounce timer for start/stop
static unsigned long lastResetBtnTime = 0; // Separate debounce timer for reset
static unsigned long lastEndTime = 0;      // Track when race ended
static bool startBtnPressed = false;       // Track press state for state machine
static const unsigned long END_START_LOCKOUT_MS = 2000; // 2s lockout after end

// Read a button with the same polarity as the pin mode we chose.
// If USE_INTERNAL_PULLUPS==1, pins are INPUT_PULLUP (pressed == LOW).
static inline uint8_t readBtn(uint8_t pin) {
  return digitalRead(pin);
}

static inline uint16_t getBtnDebounce() {
  // Use the setting if available; fall back to a safe default
  return (settings.debounceBtn > 0) ? settings.debounceBtn : 120;
}

// ---------- FreeRTOS tasks ----------
TaskHandle_t taskTiming = nullptr; // Core 1: buttons + sensors + LEDs
TaskHandle_t taskWeb    = nullptr; // Core 0: HTTP + WebSocket + OTA
TaskHandle_t taskUpload = nullptr; // Core 0: low-priority Cloudflare upload/retry

// Runs on Core 1 (time-critical: inputs + lights)
void taskTimingFn(void*) {
  // Snapshot initial button levels
  lastStartBtn = readBtn(BTN_START_STOP_PIN);
  lastResetBtn = readBtn(BTN_RESET_PIN);
  lastStartBtnTime = millis();
  lastResetBtnTime = millis();
  lastEndTime = 0;

  int lastState = -1;

  for (;;) {
    const unsigned long now = millis();
    const uint16_t db = getBtnDebounce();

    // ---- START/STOP button edge + debounce ----
    const uint8_t sNow = readBtn(BTN_START_STOP_PIN);
    if (sNow != lastStartBtn) {
      if (now - lastStartBtnTime > db) {
        lastStartBtnTime = now;
      #if USE_INTERNAL_PULLUPS
        const bool pressed = (sNow == LOW);
      #else
        const bool pressed = (sNow == HIGH);
      #endif
        if (pressed && !startBtnPressed) {
          // Press
          startBtnPressed = true;
          if (race.state == RS_IDLE || (race.state == RS_ENDED && now - lastEndTime > END_START_LOCKOUT_MS)) {
            if (settings.singleLaneTest || lights_is_fully_aligned()) {
              // IMPORTANT: lights first (queued to Core 1), then timing
              lights_start_sequence();
              timing_start();
              Serial.println("[BTN] Race started");
            } else {
              Serial.println("[BTN] Not starting: lanes not aligned");
            }
          } else if (race.state == RS_ENDED) {
            Serial.println("[BTN] Start ignored: within lockout period");
          }
        } else if (!pressed && startBtnPressed) {
          // Release
          startBtnPressed = false;
          if (race.state != RS_IDLE && race.state != RS_ENDED) {
            timing_end();
            lastEndTime = now; // Record end time
            Serial.printf("[BTN] Race ended, state=%d\n", race.state);
          }
        }
        ws_broadcast_live();
      }
      lastStartBtn = sNow;
    }

    // ---- RESET button edge + debounce ----
    const uint8_t rNow = readBtn(BTN_RESET_PIN);
    if (rNow != lastResetBtn) {
      if (now - lastResetBtnTime > db) {
        lastResetBtnTime = now;
      #if USE_INTERNAL_PULLUPS
        const bool pressed = (rNow == LOW);
      #else
        const bool pressed = (rNow == HIGH);
      #endif
        if (pressed && race.state == RS_ENDED) {
          Serial.println("[BTN] Reset pressed, resetting race");
          timing_reset_current();  // to IDLE
          lights_stop();           // queues IDLE frame on Core 1
          ws_broadcast_live();
          Serial.printf("[BTN] Race reset, new state=%d\n", race.state);
        } else if (pressed) {
          Serial.println("[BTN] Reset ignored: race not in ENDED state");
        }
      }
      lastResetBtn = rNow;
    }

    // ---- time-critical ticks (Core 1) ----
    timing_tick_inputs();   // read sensors, process edges
    lights_tick();          // drive the tree (includes queued commands)

    // Debug state transition
    if ((int)race.state != lastState) {
      Serial.printf("[STATE] Race state -> %d\n", race.state);
      lastState = (int)race.state;
    }

    // Give the scheduler a breath (~1 ms)
    vTaskDelay(1 / portTICK_PERIOD_MS);
  }
}

// Runs on Core 0 (latency-sensitive local networking + OTA)
void taskWebFn(void*) {
  for (;;) {
    sensor_test_tick(); // Passive WiFi timing experiment + wired log (Core 0)
    webapi_tick();      // HTTP + WebSocket service
    ota_tick();         // ArduinoOTA stays responsive
    vTaskDelay(2 / portTICK_PERIOD_MS);
  }
}

// Runs on Core 0 at lower priority so TLS can never hold up the tablet UI.
void taskUploadFn(void*) {
  for (;;) {
    apiupload_tick();
    vTaskDelay(10 / portTICK_PERIOD_MS);
  }
}

void setup() {
  // --- bring up serial early for debug ---
  Serial.begin(115200);
  delay(50);
  Serial.println("\n[BOOT] Flyball timer on ESP32");

  // --- file system for UI/settings ---
  if (!LittleFS.begin()) {
    Serial.println("[FS] LittleFS mount FAILED (UI may 404)");
  } else {
    Serial.println("[FS] LittleFS mount OK");
  }

  // --- sensor pins ---
#if USE_INTERNAL_PULLUPS
  pinMode(START_LEFT_PIN, INPUT_PULLUP);
  pinMode(EARLY_LEFT_PIN, INPUT_PULLUP);
  pinMode(START_RIGHT_PIN, INPUT_PULLUP);
  pinMode(EARLY_RIGHT_PIN, INPUT_PULLUP);
#else
  pinMode(START_LEFT_PIN, INPUT);
  pinMode(EARLY_LEFT_PIN, INPUT);
  pinMode(START_RIGHT_PIN, INPUT);
  pinMode(EARLY_RIGHT_PIN, INPUT);
#endif

  // --- buttons ---
#if USE_INTERNAL_PULLUPS
  pinMode(BTN_START_STOP_PIN, INPUT_PULLUP);
  pinMode(BTN_RESET_PIN,      INPUT_PULLUP);
#else
  pinMode(BTN_START_STOP_PIN, INPUT);
  pinMode(BTN_RESET_PIN,      INPUT);
#endif

  // --- subsystems ---
  settings_begin();        // loads defaults, then Settings.json if present
  apiupload_begin();       // persistent result queue + direct HTTPS sender
  lights_begin();          // LED panel init + Core-1 command queue
  timing_begin();          // EEPROM ring + clear current race

  // Register auxiliary HTTP routes before webapi_begin() starts the server.
  updateweb_begin();
  webapi_begin();          // Wi-Fi AP + optional STA + HTTP/WS
  sensor_test_begin();     // Passive wired edge interrupts + UDP test listener
  ota_begin("flyball", nullptr);

  // Help web UI responsiveness on mobile/STA
  WiFi.setSleep(false);

  // --- Start tasks on specific cores ---
  // Core map: 0 = PRO_CPU (Wi-Fi/Net), 1 = APP_CPU (user app)
  xTaskCreatePinnedToCore(taskTimingFn, "taskTiming", 4096, nullptr, 3, &taskTiming, 1); // Core 1
  xTaskCreatePinnedToCore(taskWebFn,    "taskWeb",    6144, nullptr, 3, &taskWeb,    0); // Core 0, UI first
  xTaskCreatePinnedToCore(taskUploadFn, "taskUpload", 8192, nullptr, 1, &taskUpload, 0); // Core 0, low priority

  // Tell the UI our initial state
  ws_broadcast_live();
  Serial.println("[BOOT] setup done");
}

void loop() {
  // All work happens in tasks. Keep loop minimal.
  vTaskDelay(1000 / portTICK_PERIOD_MS);
}

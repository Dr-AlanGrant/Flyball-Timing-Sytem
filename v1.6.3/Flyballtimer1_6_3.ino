#include <Arduino.h>
#include <LittleFS.h>
#include "Config.h"
#include "Settings.h"
#include "Lights.h"
#include "Timing.h"
#include "WebApi.h"
#include "Ota.h"

static uint8_t lastStartBtn = HIGH;
static uint8_t lastResetBtn = HIGH;
static unsigned long lastStartBtnTime = 0;
static unsigned long lastResetBtnTime = 0;
static unsigned long lastEndTime = 0;
static bool startBtnPressed = false;
static const unsigned long END_START_LOCKOUT_MS = 2000;

static inline uint8_t readBtn(uint8_t pin) {
  return digitalRead(pin);
}

static inline uint16_t getBtnDebounce() {
  return (settings.debounceBtn > 0) ? settings.debounceBtn : 120;
}

TaskHandle_t taskTiming = nullptr;
TaskHandle_t taskWeb = nullptr;

void taskTimingFn(void*) {
  lastStartBtn = readBtn(BTN_START_STOP_PIN);
  lastResetBtn = readBtn(BTN_RESET_PIN);
  lastStartBtnTime = millis();
  lastResetBtnTime = millis();
  lastEndTime = 0;

  int lastState = -1;

  for (;;) {
    const unsigned long now = millis();
    const uint16_t db = getBtnDebounce();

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
          startBtnPressed = true;
          if (race.state == RS_IDLE || (race.state == RS_ENDED && now - lastEndTime > END_START_LOCKOUT_MS)) {
            if (settings.singleLaneTest || lights_is_fully_aligned()) {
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
          startBtnPressed = false;
          if (race.state != RS_IDLE && race.state != RS_ENDED) {
            timing_end();
            lastEndTime = now;
            Serial.printf("[BTN] Race ended, state=%d\n", race.state);
          }
        }
        ws_broadcast_live();
      }
      lastStartBtn = sNow;
    }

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
          timing_reset_current();
          lights_stop();
          ws_broadcast_live();
          Serial.printf("[BTN] Race reset, new state=%d\n", race.state);
        } else if (pressed) {
          Serial.println("[BTN] Reset ignored: race not in ENDED state");
        }
      }
      lastResetBtn = rNow;
    }

    timing_tick_inputs();
    lights_tick();

    if ((int)race.state != lastState) {
      Serial.printf("[STATE] Race state -> %d\n", race.state);
      lastState = (int)race.state;
    }

    vTaskDelay(1 / portTICK_PERIOD_MS);
  }
}

void taskWebFn(void*) {
  for (;;) {
    webapi_tick();
    ota_tick();
    vTaskDelay(2 / portTICK_PERIOD_MS);
  }
}

void setup() {
  Serial.begin(115200);
  delay(50);
  Serial.println("\n[BOOT] Flyball timer on ESP32");

  if (!LittleFS.begin()) {
    Serial.println("[FS] LittleFS mount FAILED (UI may 404)");
  } else {
    Serial.println("[FS] LittleFS mount OK");
  }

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

#if USE_INTERNAL_PULLUPS
  pinMode(BTN_START_STOP_PIN, INPUT_PULLUP);
  pinMode(BTN_RESET_PIN, INPUT_PULLUP);
#else
  pinMode(BTN_START_STOP_PIN, INPUT);
  pinMode(BTN_RESET_PIN, INPUT);
#endif

  settings_begin();
  lights_begin();
  timing_begin();
  webapi_begin();
  ota_begin("flyball", nullptr);

  WiFi.setSleep(false);

  xTaskCreatePinnedToCore(taskTimingFn, "taskTiming", 4096, nullptr, 3, &taskTiming, 1);
  xTaskCreatePinnedToCore(taskWebFn, "taskWeb", 6144, nullptr, 2, &taskWeb, 0);

  ws_broadcast_live();
  Serial.println("[BOOT] setup done");
}

void loop() {
  vTaskDelay(1000 / portTICK_PERIOD_MS);
}

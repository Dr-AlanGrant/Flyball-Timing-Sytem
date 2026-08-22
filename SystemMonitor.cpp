#include "SystemMonitor.h"
#include "WebApi.h"

#include <ArduinoJson.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

extern TaskHandle_t taskTiming;
extern TaskHandle_t taskWeb;

namespace {

struct LoadMeter {
  volatile uint32_t busyUs = 0;
  volatile uint32_t windowStartMs = 0;
  volatile uint16_t permille = 0;   // 1000 = 100.0%
};

LoadMeter timingMeter;
LoadMeter webMeter;
volatile int8_t timingCore = -1;
volatile int8_t webCore = -1;

void recordLoad(LoadMeter& m, uint32_t busyUs) {
  const uint32_t nowMs = millis();
  if (m.windowStartMs == 0) m.windowStartMs = nowMs;
  m.busyUs += busyUs;

  const uint32_t elapsedMs = nowMs - m.windowStartMs;
  if (elapsedMs >= 1000) {
    // busyUs / elapsedMs has units of permille because 1000 us = 1 ms.
    uint32_t p = m.busyUs / (elapsedMs ? elapsedMs : 1);
    if (p > 1000) p = 1000;
    m.permille = (uint16_t)p;
    m.busyUs = 0;
    m.windowStartMs = nowMs;
  }
}

uint32_t stackFreeBytes(TaskHandle_t task) {
  if (!task) return 0;
  return (uint32_t)uxTaskGetStackHighWaterMark(task) * (uint32_t)sizeof(StackType_t);
}

void handleSystem() {
  StaticJsonDocument<768> d;
  d["chip"] = ESP.getChipModel();
  d["cpuMHz"] = ESP.getCpuFreqMHz();
#if defined(CONFIG_FREERTOS_UNICORE) && CONFIG_FREERTOS_UNICORE
  d["cores"] = 1;
#else
  d["cores"] = 2;
#endif
  d["timingCore"] = (int)timingCore;
  d["webCore"] = (int)webCore;
  d["timingTaskLoadPct"] = ((float)timingMeter.permille) / 10.0f;
  d["webTaskLoadPct"] = ((float)webMeter.permille) / 10.0f;
  d["freeHeap"] = ESP.getFreeHeap();
  d["minFreeHeap"] = ESP.getMinFreeHeap();
  d["timingStackFree"] = stackFreeBytes(taskTiming);
  d["webStackFree"] = stackFreeBytes(taskWeb);
  d["uptimeMs"] = millis();

  String out;
  serializeJson(d, out);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", out);
}

} // namespace

void system_monitor_begin() {
  server.on("/v1/system", HTTP_GET, handleSystem);
}

void system_monitor_timing_started() {
  timingCore = (int8_t)xPortGetCoreID();
}

void system_monitor_web_started() {
  webCore = (int8_t)xPortGetCoreID();
}

void system_monitor_record_timing(uint32_t busyUs) {
  recordLoad(timingMeter, busyUs);
}

void system_monitor_record_web(uint32_t busyUs) {
  recordLoad(webMeter, busyUs);
}

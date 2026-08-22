#pragma once

#include <Arduino.h>

// Register /v1/system. Call before webapi_begin() starts the HTTP server.
void system_monitor_begin();

// Called from the pinned tasks so the UI can verify actual placement and
// estimate how much wall time each of our application tasks is consuming.
void system_monitor_timing_started();
void system_monitor_web_started();
void system_monitor_record_timing(uint32_t busyUs);
void system_monitor_record_web(uint32_t busyUs);

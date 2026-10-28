#pragma once
#include <Arduino.h>
#include <WebServer.h>

// Passive experiment. This must not change timing, faults, buttons, or LEDs.
// Call begin() after WiFi AP starts; call tick() from the network task (Core 0).
void sensor_test_begin();
void sensor_test_tick();
void sensor_test_register_routes(WebServer& server);

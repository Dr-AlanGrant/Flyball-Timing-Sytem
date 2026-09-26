#pragma once

#include <Arduino.h>

// Persistent final-result queue with direct HTTPS upload from the ESP32.
// Failed uploads stay in LittleFS and are retried automatically.
void apiupload_begin();
void apiupload_queue_final();
void apiupload_tick();

String apiupload_status_json();

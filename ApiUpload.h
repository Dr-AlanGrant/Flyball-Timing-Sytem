#pragma once

#include <Arduino.h>

// Queue-only API bridge.
// The ESP32 never opens an outbound HTTPS connection. Final results are saved
// to LittleFS, then the browser UI forwards them to Cloudflare and ACKs them.
void apiupload_begin();
void apiupload_queue_final();

String apiupload_status_json();
String apiupload_pending_json();
bool   apiupload_ack(uint32_t run);

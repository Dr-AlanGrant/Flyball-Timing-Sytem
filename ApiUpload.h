#pragma once

#include <Arduino.h>

// Final-result uploader. Timing remains fully local; network work is performed
// from the web/network task only.
void apiupload_begin();
void apiupload_queue_final();
void apiupload_tick();

String apiupload_status_json();

#pragma once
#include <Arduino.h>

void ota_begin(const char* hostname, const char* password = nullptr);
void ota_tick();

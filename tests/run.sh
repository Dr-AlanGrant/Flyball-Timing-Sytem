#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/freertos"
for name in EEPROM.h esp_timer.h freertos/semphr.h WiFi.h WebServer.h WebSocketsServer.h FastLED.h; do
  touch "$tmp/$name"
done
cat > "$tmp/Arduino.h" <<'STUB'
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <cassert>
using String=std::string;
struct CRGB { CRGB(int,int,int){} };
struct WebSocketsServer {};
struct WebServer {
 String csv;
 void setContentLength(int){}
 void send(int,const char*,const char*){}
 void sendContent(const char* s){csv+=s;}
};
struct MockEEPROM {
 void begin(int){}
 template<class T>void get(int,T& t){t=T{};}
 template<class T>void put(int,const T&){}
 void commit(){}
} EEPROM;
struct {void println(const char*){}} Serial;
#define IRAM_ATTR
#define CONTENT_LENGTH_UNKNOWN -1
using SemaphoreHandle_t=int;
#define xSemaphoreCreateMutex() 1
static bool locked;
#define xSemaphoreTake(m,d) do{assert(!locked);locked=true;}while(0)
#define xSemaphoreGive(m) do{assert(locked);locked=false;}while(0)
#define portMUX_TYPE int
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(m) ((void)(m))
#define portEXIT_CRITICAL(m) ((void)(m))
#define portENTER_CRITICAL_ISR portENTER_CRITICAL
#define portEXIT_CRITICAL_ISR portEXIT_CRITICAL
static int64_t clockUs;
int64_t esp_timer_get_time(){return clockUs;}
STUB
${CXX:-g++} -std=c++11 -O2 -Wall -Wextra -Werror -I"$tmp" -I. tests/sim.cc -o "$tmp/sim"
"$tmp/sim"

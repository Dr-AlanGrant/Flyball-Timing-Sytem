#pragma once
#include <FastLED.h>
#include "Config.h"
#include "Settings.h"

static const CRGB COL_OFF = CRGB(0,0,0);
static const CRGB COL_BLUE = CRGB(0,0,255);
static const CRGB COL_YELL = CRGB(255,180,0);
static const CRGB COL_GREEN = CRGB(0,255,0);
static const CRGB COL_RED = CRGB(255,0,0);

extern CRGB leds[NUM_LEDS];

struct LightsRuntime {
  bool running = false;
  bool greenStamped = false;
  unsigned long greenAt = 0;
  unsigned long seqStart = 0;
  uint8_t phase = 0;
  unsigned long faultUntil[2] = {0,0};
  bool faultShown[2] = {false,false};
  int8_t winner = -1;
};

extern LightsRuntime lights;

void lights_begin();
void lights_stop();
void lights_start_sequence();
void lights_tick();
void lights_show_idle();
void lights_show_ended();
bool lights_is_lane_aligned_left();
bool lights_is_lane_aligned_right();
bool lights_is_fully_aligned();
void lights_fault_flash(uint8_t lane);
void lights_set_winner(int8_t lane);

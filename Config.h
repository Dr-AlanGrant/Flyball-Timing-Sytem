#ifndef CONFIG_H
#define CONFIG_H

// ===== Pins & Hardware =====
#define LED_PIN        23
#define LED_TYPE       WS2812B
#define LED_ORDER      GRB

// ===== Matrix / panel layout =====
#define PANEL_W        5
#define PANEL_H        5
#define PANEL_COUNT    8
#define NUM_LEDS_PER_PANEL (PANEL_W * PANEL_H)

// --- Panel indices (as you’ve been using) ---
#define P_BLUE_F  7
#define P_BLUE_B  6
#define P_Y1_F    5
#define P_Y1_B    4
#define P_Y2_F    3
#define P_Y2_B    2
#define P_GRN_F   1
#define P_GRN_B   0

// Most 5×5 panels are serpentine-per-row
#define SERPENTINE_IN_PANEL 1

// Temporary hardware workaround:
// The first yellow pair also displays BLUE because the downstream blue panels
// are currently unreachable after a failed panel data-out path.
// Set back to 0 after the bad panel is replaced/repaired.
#define TEMP_BLUE_PANEL_WORKAROUND 1

// ===== Fault indicator mode =====
// 0 = use external WS2812 “fault strips” AFTER the panels (left/right)
// 1 = draw faults on the GREEN panel columns (left=col0, right=col4) in red
#ifndef FAULT_INDICATOR_MODE
#define FAULT_INDICATOR_MODE 1
#endif

// Compatibility flag used by Lights.cpp.
#define USE_FAULT_STRIPS (FAULT_INDICATOR_MODE == 0)

// If you later add the strips, set MODE=0 and size them here:
#ifndef FAULT_LEDS_PER_SIDE
#define FAULT_LEDS_PER_SIDE 7
#endif

#if (FAULT_INDICATOR_MODE == 0)
// ---- External strip geometry (tail of the chain) ----
#define NUM_FAULT_LEDS      (FAULT_LEDS_PER_SIDE * 2)
#define FAULT_LEFT_BASE     (PANEL_COUNT * NUM_LEDS_PER_PANEL)
#define FAULT_RIGHT_BASE    (FAULT_LEFT_BASE + FAULT_LEDS_PER_SIDE)
#define NUM_LEDS  (PANEL_COUNT * NUM_LEDS_PER_PANEL + NUM_FAULT_LEDS)
#else
// ---- Use GREEN panel columns; no extra LEDs on the chain ----
#define NUM_LEDS  (PANEL_COUNT * NUM_LEDS_PER_PANEL)
#endif

// ===== Sensors =====
#define START_LEFT_PIN       21
#define EARLY_LEFT_PIN       22
#define START_RIGHT_PIN      17
#define EARLY_RIGHT_PIN      5

// 1 = sensors HIGH when blocked; 0 = sensors LOW when blocked
#define SENSOR_ACTIVE_HIGH   1
#define USE_INTERNAL_PULLUPS 1

// Remote buttons
#define BTN_START_STOP_PIN   16
#define BTN_RESET_PIN        4

// ===== Behavior Defaults =====
#define DEF_MAX_DOGS            10
#define DEF_DEBOUNCE_MS_START   150
#define DEF_DEBOUNCE_MS_EARLY   150
#define DEF_DEBOUNCE_MS_BTN     80

// Tree timings (ms after sequence start)
#define DEF_LIGHT_BLUE_MS       1000
#define DEF_LIGHT_Y1_AT         2000
#define DEF_LIGHT_Y2_AT         3000
#define DEF_LIGHT_GREEN_AT      3000

// AP defaults
#define DEF_AP_SSID   "FlyballAP1"
#define DEF_AP_PASS   "flyball1"

// EEPROM races
#define MAX_RACES_SAVED     40

#endif

#include "Lights.h"
#include "Settings.h"
#include "Config.h"
#include "Timing.h"
#include "WebApi.h"
#include <FastLED.h>

// === NEW: FreeRTOS sync/queue for cross-core safety ===
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

CRGB leds[NUM_LEDS];
LightsRuntime lights;

static constexpr unsigned long PRESTART_PAUSE_MS = 1000; // 1s all-off before tree


// ---------- Command queue so only Core 1 draws ----------
enum class LightsCmd : uint8_t {
  START_SEQUENCE,
  STOP,
  SHOW_IDLE,
  SHOW_ENDED,
  FAULT,          // arg = lane (0/1)
  SET_WINNER,     // arg = lane (-1 none, 0 left, 1 right)
};

struct LightsMsg {
  LightsCmd cmd;
  int8_t    arg;   // lane or -1
};
static QueueHandle_t gLightsQ = nullptr;

static inline void lights_post(LightsCmd c, int8_t arg = -1) {
  if (!gLightsQ) return;
  LightsMsg m{c, arg};
  xQueueSend(gLightsQ, &m, 0);
}

// ===== Mapping helpers =====
static uint16_t panelBaseIndex(uint8_t panelIndex) {
  return (uint16_t)panelIndex * NUM_LEDS_PER_PANEL;
}
static uint16_t panelXY(uint8_t panelIndex, uint8_t x, uint8_t y) {
  if (x >= PANEL_W) x = PANEL_W - 1;
  if (y >= PANEL_H) y = PANEL_H - 1;
  const uint16_t base = panelBaseIndex(panelIndex);
#if SERPENTINE_IN_PANEL
  if (y & 0x1) return base + (y * PANEL_W) + (PANEL_W - 1 - x);
  else         return base + (y * PANEL_W) + x;
#else
  return base + (y * PANEL_W) + x;
#endif
}

static inline void setPanelPixel(uint8_t p, uint8_t x, uint8_t y, const CRGB& c) {
  leds[panelXY(p, x, y)] = c;
}
static inline void fillPanel(uint8_t p, const CRGB& c) {
  const uint16_t base = panelBaseIndex(p);
  for (uint16_t i=0;i<NUM_LEDS_PER_PANEL;++i) leds[base+i] = c;
}
static inline void fillAll(const CRGB& c) {
  for (uint16_t i=0;i<NUM_LEDS;++i) leds[i] = c;
}

// ===== Power caps / brightness =====
static void applyPowerCaps() {
  static int lastMa = -1;
  static int lastBrightness = -1;

  uint16_t ma = settings.powerMa;
  if (ma < 100) ma = 2500;
  const int brightness = settings.brightness ? settings.brightness : 96;

  // These settings rarely change. Avoid reconfiguring FastLED every 1 ms tick.
  if ((int)ma == lastMa && brightness == lastBrightness) return;

  FastLED.setMaxPowerInVoltsAndMilliamps(5, ma);
  FastLED.setBrightness(brightness);
  FastLED.setDither(0);
  FastLED.setMaxRefreshRate(60);
  lastMa = (int)ma;
  lastBrightness = brightness;
}

// ===== Sensor helpers =====
static inline bool beam_is_clear(int pin) {
  const int lvl = digitalRead(pin);
#if SENSOR_ACTIVE_HIGH
  return (lvl == LOW);
#else
  return (lvl == HIGH);
#endif
}
static inline bool beam_blocked(int pin) {
  const int lvl = digitalRead(pin);
#if SENSOR_ACTIVE_HIGH
  return (lvl == HIGH);
#else
  return (lvl == LOW);
#endif
}

bool lights_is_lane_aligned_left() {
  return beam_is_clear(START_LEFT_PIN) && beam_is_clear(EARLY_LEFT_PIN);
}
bool lights_is_lane_aligned_right() {
  return beam_is_clear(START_RIGHT_PIN) && beam_is_clear(EARLY_RIGHT_PIN);
}
bool lights_is_fully_aligned() {
  return lights_is_lane_aligned_left() && (settings.singleLaneTest || lights_is_lane_aligned_right());
}

// ===== Tree phases =====
static inline void show_none()    { fillAll(COL_OFF); }
static inline void show_blue() {
#if TEMP_BLUE_PANEL_WORKAROUND
  // TEMP: use the first yellow pair for BLUE. The normal sequence redraws
  // these same panels yellow at Y1, so they visibly switch BLUE -> YELLOW.
  fillPanel(P_Y1_F, COL_BLUE);
  fillPanel(P_Y1_B, COL_BLUE);
#else
  fillPanel(P_BLUE_F, COL_BLUE);
  fillPanel(P_BLUE_B, COL_BLUE);
#endif
}
static inline void show_yellow1() { fillPanel(P_Y1_F,  COL_YELL);   fillPanel(P_Y1_B,  COL_YELL); }
static inline void show_yellow2() { fillPanel(P_Y2_F,  COL_YELL);   fillPanel(P_Y2_B,  COL_YELL); }
static inline void show_green()   { fillPanel(P_GRN_F, COL_GREEN);  fillPanel(P_GRN_B, COL_GREEN); }

// ===== “Ready” strip on both GREEN panels (bottom row y=4) =====
static void draw_ready_strip(bool leftOK, bool idleOK, bool rightOK) {
  for (uint8_t x=0;x<PANEL_W;++x) {
    setPanelPixel(P_GRN_F, x, 4, COL_OFF);
    setPanelPixel(P_GRN_B, x, 4, COL_OFF);
  }

  // Front panel
  if (leftOK)  setPanelPixel(P_GRN_F, 0, 4, COL_GREEN);
  if (idleOK)  setPanelPixel(P_GRN_F, 2, 4, COL_GREEN);
  if (rightOK) setPanelPixel(P_GRN_F, 4, 4, COL_GREEN);

  // Rear panel. Keep the same logical orientation for the first hardware test.
  // If the rear panel is physically upside down, only this rear mapping needs
  // to be adjusted; timing and front-panel behavior remain unchanged.
  if (leftOK)  setPanelPixel(P_GRN_B, 0, 4, COL_GREEN);
  if (idleOK)  setPanelPixel(P_GRN_B, 2, 4, COL_GREEN);
  if (rightOK) setPanelPixel(P_GRN_B, 4, 4, COL_GREEN);
}

// ===== Fault indicator primitives =====
#if USE_FAULT_STRIPS
  static inline void fillFaultIndicator(uint8_t lane, const CRGB& c) {
    const uint16_t base = (lane == 0) ? FAULT_LEFT_BASE : FAULT_RIGHT_BASE;
    for (uint16_t i=0;i<FAULT_LEDS_PER_SIDE;++i) leds[base+i] = c;
  }
#else
  // No extra LEDs. Use matching columns on both GREEN panels:
  // lane 0 (LEFT)  -> x = 0 (5 pixels high)
  // lane 1 (RIGHT) -> x = 4
  // Rear panel currently uses the same logical orientation as the front.
  static inline void fillFaultIndicator(uint8_t lane, const CRGB& c) {
    const uint8_t x = (lane == 0) ? 0 : (PANEL_W - 1);
    for (uint8_t y=0;y<PANEL_H;++y) {
      setPanelPixel(P_GRN_F, x, y, c);
      setPanelPixel(P_GRN_B, x, y, c);
    }
  }
#endif

// ===== Winner control (sticky until cleared) =====
void lights_set_winner(int8_t lane) {
  // Enqueue so drawing stays on Core 1
  lights_post(LightsCmd::SET_WINNER, (lane >= -1 && lane <= 1) ? lane : -1);
}

// ===== Internal render helpers (Core 1 only) =====
static void do_show_idle() {
  show_none();
  draw_ready_strip(lights_is_lane_aligned_left(), /*idleOK=*/true, lights_is_lane_aligned_right());
  const unsigned long now = millis();
  for (uint8_t lane=0; lane<2; ++lane) {
    if (now < lights.faultUntil[lane]) fillFaultIndicator(lane, COL_RED);
  }
  // NOTE: No winner overlay in IDLE; winner shows only in ENDED.
  FastLED.show();
}

static void do_show_ended() {
  show_none();  // winner/faults only
  const unsigned long now = millis();
  for (uint8_t lane=0; lane<2; ++lane) {
    if (race.state == RS_ENDED && lights.winner == (int8_t)lane) {
      fillFaultIndicator(lane, COL_GREEN);      // winner sticks green
    } else if (now < lights.faultUntil[lane]) {
      fillFaultIndicator(lane, COL_RED);        // transient fault flash
    }
  }
  FastLED.show();
}

static void do_stop() {
  lights.running      = false;
  lights.greenStamped = false;
  lights.greenAt      = 0;
  lights.seqStart     = 0;
  lights.phase        = 0;
  if (race.state == RS_ENDED) do_show_ended();
  else                        do_show_idle();
}

static void do_start_sequence() {
  if (lights.running) return;

  // START_SEQUENCE is queued so all LED drawing stays on Core 1.
  // By the time this command is drained, timing_start() may already have
  // moved the race from IDLE to COUNTDOWN. Both states are valid here.
  if (race.state != RS_IDLE && race.state != RS_COUNTDOWN) return;
  if (!lights_is_fully_aligned()) { do_show_idle(); return; }

  lights.running      = true;
  lights.greenStamped = false;
  lights.greenAt      = 0;
  lights.seqStart     = millis();
  lights.phase        = 0;

  show_none();
  // keep any active fault overlay visible
  const unsigned long now = millis();
  for (uint8_t lane=0; lane<2; ++lane) {
    if (now < lights.faultUntil[lane]) fillFaultIndicator(lane, COL_RED);
  }
  FastLED.show();
}

static void do_fault_flash(uint8_t lane) {
  const unsigned long now = millis();
  lights.faultUntil[lane] = now + 2000; // 2s flash
  lights.faultShown[lane] = true;
  fillFaultIndicator(lane, COL_RED);
  FastLED.show();
}

// ===== PUBLIC API (now just enqueue commands) =====
void lights_show_idle()   { lights_post(LightsCmd::SHOW_IDLE); }
void lights_show_ended()  { lights_post(LightsCmd::SHOW_ENDED); }
void lights_stop()        { lights_post(LightsCmd::STOP); }
void lights_start_sequence(){ lights_post(LightsCmd::START_SEQUENCE); }
void lights_fault_flash(uint8_t lane) { lights_post(LightsCmd::FAULT, (int8_t)lane); }

// ===== Lifecycle =====
void lights_begin() {
#if USE_INTERNAL_PULLUPS
  pinMode(START_LEFT_PIN,  INPUT_PULLUP);
  pinMode(EARLY_LEFT_PIN,  INPUT_PULLUP);
  pinMode(START_RIGHT_PIN, INPUT_PULLUP);
  pinMode(EARLY_RIGHT_PIN, INPUT_PULLUP);
#else
  pinMode(START_LEFT_PIN,  INPUT);
  pinMode(EARLY_LEFT_PIN,  INPUT);
  pinMode(START_RIGHT_PIN, INPUT);
  pinMode(EARLY_RIGHT_PIN, INPUT);
#endif

  if (!gLightsQ)  gLightsQ  = xQueueCreate(12, sizeof(LightsMsg));

  FastLED.addLeds<NEOPIXEL, LED_PIN>(leds, NUM_LEDS);
  applyPowerCaps();

  lights.running       = false;
  lights.greenStamped  = false;
  lights.greenAt       = 0;
  lights.seqStart      = 0;
  lights.phase         = 0;
  lights.faultUntil[0] = lights.faultUntil[1] = 0;
  lights.faultShown[0] = lights.faultShown[1] = false;
  lights.winner        = -1;   // start with no winner

  // Draw idle immediately on Core 1 tick; also okay to do right now:
  do_show_idle();
}

void lights_tick() {
  applyPowerCaps();

  // ---- Drain any posted commands (non-blocking) ----
  LightsMsg m;
  while (gLightsQ && xQueueReceive(gLightsQ, &m, 0) == pdTRUE) {
    switch (m.cmd) {
      case LightsCmd::START_SEQUENCE: do_start_sequence(); break;
      case LightsCmd::STOP:           do_stop();           break;
      case LightsCmd::SHOW_IDLE:      do_show_idle();      break;
      case LightsCmd::SHOW_ENDED:     do_show_ended();     break;
      case LightsCmd::FAULT:          if (m.arg==0||m.arg==1) do_fault_flash((uint8_t)m.arg); break;
      case LightsCmd::SET_WINNER:     lights.winner = (m.arg >= -1 && m.arg <= 1) ? m.arg : -1;
                                      if (!lights.running && race.state == RS_ENDED) do_show_ended();
                                      break;
    }
  }

  const unsigned long now = millis();

  // If not running, redraw only when the static display actually changes.
  // A WS2812 show for all 200 pixels takes several milliseconds, so doing it
  // every ~1 ms timing tick can starve the physical button and beam inputs.
  if (!lights.running) {
    static bool staticFrameValid = false;
    static int lastStaticState = -1;
    static bool lastLeftAligned = false;
    static bool lastRightAligned = false;
    static int8_t lastStaticWinner = -2;

    const bool leftAligned = lights_is_lane_aligned_left();
    const bool rightAligned = lights_is_lane_aligned_right();
    bool needStaticShow = !staticFrameValid
                       || lastStaticState != (int)race.state
                       || lastLeftAligned != leftAligned
                       || lastRightAligned != rightAligned
                       || lastStaticWinner != lights.winner;

    // Fault expiration is also a display change.
    for (uint8_t lane=0; lane<2; ++lane) {
      const bool faultNow = (now < lights.faultUntil[lane]);
      if (faultNow != lights.faultShown[lane]) {
        lights.faultShown[lane] = faultNow;
        needStaticShow = true;
      }
    }

    if (needStaticShow) {
      if (race.state == RS_ENDED) do_show_ended();
      else                        do_show_idle();
      staticFrameValid = true;
      lastStaticState = (int)race.state;
      lastLeftAligned = leftAligned;
      lastRightAligned = rightAligned;
      lastStaticWinner = lights.winner;
    }
    return;
  }

  // ---- Running: tree state machine ----
  const unsigned long BLUE_END   = PRESTART_PAUSE_MS + (unsigned long)DEF_LIGHT_BLUE_MS;
  const unsigned long Y1_END     = PRESTART_PAUSE_MS + (unsigned long)DEF_LIGHT_Y1_AT;
  const unsigned long Y2_END     = PRESTART_PAUSE_MS + (unsigned long)DEF_LIGHT_Y2_AT;
  const unsigned long GREEN_AT   = PRESTART_PAUSE_MS + (unsigned long)DEF_LIGHT_GREEN_AT;
  const unsigned long GREEN_END  = GREEN_AT + (unsigned long)DEF_LIGHT_BLUE_MS;

  uint8_t desiredPhase;
  if (now - lights.seqStart < PRESTART_PAUSE_MS)      desiredPhase = 0;
  else if (now - lights.seqStart < BLUE_END)          desiredPhase = 1;
  else if (now - lights.seqStart < Y1_END)            desiredPhase = 2;
  else if (now - lights.seqStart < Y2_END)            desiredPhase = 3;
  else if (now - lights.seqStart < GREEN_AT)          desiredPhase = 3;
  else if (now - lights.seqStart < GREEN_END)         desiredPhase = 4;
  else                                                desiredPhase = 5;

  bool needShow = false;

  if (desiredPhase != lights.phase) {
    lights.phase = desiredPhase;

    switch (lights.phase) {
      case 0: show_none(); break;
      case 1: show_none(); show_blue(); break;
      case 2: show_none(); show_blue(); show_yellow1(); break;
      case 3: show_none(); show_blue(); show_yellow1(); show_yellow2(); break;
      case 4:
        show_none();
        show_blue(); show_yellow1(); show_yellow2(); show_green();
        if (!lights.greenStamped) {
          lights.greenStamped = true;
          lights.greenAt = now;
          race.greenAt   = now;
          race.state     = RS_GREEN;
          ws_broadcast_live();
        }
        break;
      case 5: show_none(); break; // blackout while race runs
    }

    // Re-apply any active fault overlays after a phase redraw
    for (uint8_t lane=0; lane<2; ++lane) {
      if (now < lights.faultUntil[lane]) {
        fillFaultIndicator(lane, COL_RED);
      }
    }
    needShow = true;
  }

  // Overlay any active fault flashes and manage their lifetimes
  for (uint8_t lane=0; lane<2; ++lane) {
    const bool shouldBeOn = (now < lights.faultUntil[lane]);
    if (shouldBeOn != lights.faultShown[lane]) {
      lights.faultShown[lane] = shouldBeOn;
      fillFaultIndicator(lane, shouldBeOn ? COL_RED : COL_OFF);
      needShow = true;
    } else if (shouldBeOn && lights.phase == 0) {
      // ensure overlay persists when base just cleared in phase 0
      fillFaultIndicator(lane, COL_RED);
      needShow = true;
    }
  }

  if (needShow) FastLED.show();
}

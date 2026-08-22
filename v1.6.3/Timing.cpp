#include "Timing.h"
#include "Config.h"
#include "Settings.h"
#include "WebApi.h"
#include "Lights.h"
#include <EEPROM.h>
#include <math.h>

#define DEBUG_TIMING 0
#if DEBUG_TIMING
  #define DBG(...) do { Serial.printf(__VA_ARGS__); } while(0)
#else
  #define DBG(...)
#endif

static const uint16_t DEBOUNCE_S_MS = 8;
static const uint16_t DEBOUNCE_P_MS = 8;
static const uint16_t MIN_S2S_MS = 120;
static const uint16_t MIN_COURSE_MS = 0;
static const uint16_t BLOCK_BOTH_MS = 3000;
static const unsigned long END_LOCKOUT_MS = 5000;

#ifndef SENSOR_ACTIVE_HIGH
#define SENSOR_ACTIVE_HIGH 1
#endif

#ifndef COUNTDOWN_TO_GREEN_MS
#define COUNTDOWN_TO_GREEN_MS 4000
#endif

static inline bool rising_to_active(int prev, int cur) {
  if (SENSOR_ACTIVE_HIGH) return (prev == LOW && cur == HIGH);
  else return (prev == HIGH && cur == LOW);
}

Race race;

struct LaneRuntime {
  int prevS = -1, prevP = -1;
  unsigned long dS = 0, dP = 0;
  unsigned long blockBothUntil = 0;
  unsigned long lastAcceptedS = 0;
  bool sawPsinceBlock = false;
};

static LaneRuntime LRT[2];
static inline LaneRuntime& laneRt(LaneId lane) { return LRT[(int)lane]; }

static void lane_clear(LaneData& L) { memset(&L, 0, sizeof(L)); }
static int open_dog(const LaneData& L) {
  for (int i = 0; i < DEF_MAX_DOGS; i++) if (L.started[i] && !L.finished[i]) return i;
  return -1;
}
static void rt_clear_lane(LaneRuntime& R) {
  R.prevS = R.prevP = -1;
  R.dS = R.dP = 0;
  R.blockBothUntil = 0;
  R.lastAcceptedS = 0;
  R.sawPsinceBlock = false;
}

static float lane_total_time_if_valid(LaneId lane) {
  const float t = get_total_time(lane);
  const uint8_t n = race.lanes[lane].finishedCount;
  return (n > 0 && t > 0.0f) ? t : 0.0f;
}

static int8_t compute_winner() {
  const float Lt = lane_total_time_if_valid(LEFT_LANE);
  const float Rt = lane_total_time_if_valid(RIGHT_LANE);
  if (Lt > 0.0f && Rt <= 0.0f) return 0;
  if (Rt > 0.0f && Lt <= 0.0f) return 1;
  if (Lt > 0.0f && Rt > 0.0f) {
    const float eps = 0.0005f;
    if (fabsf(Lt - Rt) < eps) return -1;
    return (Lt < Rt) ? 0 : 1;
  }
  return -1;
}

static const int EE_MAGIC_ADDR = 0;
static const uint32_t EE_MAGIC = 0xF17BA11;
static const int EE_HEAD_ADDR = EE_MAGIC_ADDR + sizeof(EE_MAGIC);
static const int EE_SLOT_SIZE = sizeof(SavedRace);
static const int EE_SLOTS_ADDR = EE_HEAD_ADDR + sizeof(uint8_t);

static uint8_t read_head() { uint8_t h; EEPROM.get(EE_HEAD_ADDR, h); return (h < MAX_RACES_SAVED) ? h : 0; }
static void write_head(uint8_t h) { EEPROM.put(EE_HEAD_ADDR, h); EEPROM.commit(); }
static void write_slot(uint8_t slot, const SavedRace& r) { EEPROM.put(EE_SLOTS_ADDR + slot * EE_SLOT_SIZE, r); EEPROM.commit(); }
static void read_slot(uint8_t slot, SavedRace& r) { EEPROM.get(EE_SLOTS_ADDR + slot * EE_SLOT_SIZE, r); }

uint8_t timing_saved_count() { return MAX_RACES_SAVED; }
bool timing_get_saved(uint8_t idxFromNewest, SavedRace& out) {
  uint8_t head; EEPROM.get(EE_HEAD_ADDR, head);
  if (head >= MAX_RACES_SAVED) head = 0;
  if (idxFromNewest >= MAX_RACES_SAVED) return false;
  int slot = (int)head - 1 - (int)idxFromNewest;
  while (slot < 0) slot += MAX_RACES_SAVED;
  read_slot((uint8_t)slot, out);
  return out.seqStart != 0;
}

static bool accept_start(LaneId lane, int idx, unsigned long tS) {
  LaneData& L = race.lanes[lane];
  LaneRuntime& R = laneRt(lane);

  if (tS < R.blockBothUntil) return false;
  if (idx >= (int)settings.maxDogs) return false;
  if ((long)tS < (long)R.lastAcceptedS + (long)MIN_S2S_MS) return false;

  L.startMs[idx] = tS;
  L.started[idx] = true;
  L.nextDogToStart = idx + 1;
  if (idx > 0) L.s2sMs[idx] = (unsigned long)((long)tS - (long)L.startMs[idx - 1]);

  R.lastAcceptedS = tS;
  R.blockBothUntil = tS + BLOCK_BOTH_MS;
  R.sawPsinceBlock = false;

  if (idx == 0) {
    unsigned long greenRef = (race.greenAt > 0)
        ? race.greenAt
        : (race.startedAt > 0 ? race.startedAt + COUNTDOWN_TO_GREEN_MS : tS);

    long delta = (long)tS - (long)greenRef;
    L.startTimeSec = (float)delta / 1000.0f;

    if (delta < 0) {
      L.dogFaults[0] = true;
      L.provisionalFault[0] = true;
      lights_fault_flash((uint8_t)lane);
      ws_broadcast_live();
    }
  }

  if (race.state == RS_GREEN) {
    race.state = RS_RUNNING;
    ws_broadcast_live();
  }
  return true;
}

static void accept_finish(LaneId lane, int idx, unsigned long tS) {
  LaneData& L = race.lanes[lane];

  if (MIN_COURSE_MS > 0 && L.startMs[idx] &&
      (long)tS < (long)L.startMs[idx] + (long)MIN_COURSE_MS) return;

  L.returnMs[idx] = tS;
  L.finished[idx] = true;
  L.finishedCount = max(L.finishedCount, (uint8_t)(idx + 1));
  L.dogTimes[idx] = (float)((long)tS - (long)L.startMs[idx]) / 1000.0f;
  ws_broadcast_live();
}

static void handle_S_edge(LaneId lane, unsigned long tS) {
  LaneData& L = race.lanes[lane];
  LaneRuntime& R = laneRt(lane);

  if (tS < R.blockBothUntil) return;

  int cur = open_dog(L);
  if (cur >= 0) accept_finish(lane, cur, tS);

  int n = L.nextDogToStart;
  bool early = false;
  if (n > 0) early = !R.sawPsinceBlock;

  bool accepted = accept_start(lane, n, tS);
  if (!accepted) return;

  if (early) {
    LaneData& L2 = race.lanes[lane];
    L2.dogFaults[n] = true;
    L2.provisionalFault[n] = true;
    lights_fault_flash((uint8_t)lane);
    ws_broadcast_live();
  }
}

static void handle_P_edge(LaneId lane, unsigned long tP) {
  LaneRuntime& R = laneRt(lane);
  if (tP < R.blockBothUntil) return;
  if (!R.sawPsinceBlock) R.sawPsinceBlock = true;
}

void timing_begin() {
  EEPROM.begin(EE_SLOTS_ADDR + (MAX_RACES_SAVED * EE_SLOT_SIZE));
  uint32_t magic = 0; EEPROM.get(EE_MAGIC_ADDR, magic);
  if (magic != EE_MAGIC) {
    EEPROM.put(EE_MAGIC_ADDR, EE_MAGIC);
    write_head(0);
    SavedRace blank{}; for (int i = 0; i < MAX_RACES_SAVED; i++) write_slot(i, blank);
  }

  if (settings.maxDogs == 0 || settings.maxDogs > DEF_MAX_DOGS) settings.maxDogs = DEF_MAX_DOGS;
  timing_reset_current();
}

void timing_reset_current() {
  race = Race{};
  race.state = RS_IDLE;
  race.winner = -1;
  lane_clear(race.lanes[LEFT_LANE]);
  lane_clear(race.lanes[RIGHT_LANE]);

  for (int i = 0; i < 2; ++i) {
    rt_clear_lane(LRT[i]);
    LRT[i].prevS = digitalRead(i==0 ? START_LEFT_PIN : START_RIGHT_PIN);
    LRT[i].prevP = digitalRead(i==0 ? EARLY_LEFT_PIN : EARLY_RIGHT_PIN);
  }

  lights_set_winner(-1);
}

void timing_start() {
  timing_reset_current();
  race.state = RS_COUNTDOWN;
  race.startedAt = millis();
}

void timing_end() {
  if (race.startedAt == 0) return;
  if (millis() - race.startedAt < END_LOCKOUT_MS) return;

  race.state = RS_ENDED;
  race.winner = compute_winner();
  lights_set_winner(race.winner);
  save_current_race();
  lights_show_ended();
  ws_broadcast_live();
}

void timing_tick_inputs() {
  if (race.state == RS_IDLE || race.state == RS_ENDED) return;

  if (race.state == RS_COUNTDOWN && race.greenAt > 0) {
    race.state = RS_GREEN;
    ws_broadcast_live();
  }

  const unsigned long now = millis();
  int ls = digitalRead(START_LEFT_PIN);
  int lp = digitalRead(EARLY_LEFT_PIN);
  int rs = digitalRead(START_RIGHT_PIN);
  int rp = digitalRead(EARLY_RIGHT_PIN);

  {
    LaneRuntime& R = laneRt(LEFT_LANE);
    bool sEdge = rising_to_active(R.prevS, ls) && (now - R.dS >= DEBOUNCE_S_MS);
    bool pEdge = rising_to_active(R.prevP, lp) && (now - R.dP >= DEBOUNCE_P_MS);

    if (pEdge && sEdge) {
      R.dP = now; handle_P_edge(LEFT_LANE, now);
      R.dS = now; handle_S_edge(LEFT_LANE, now);
    } else {
      if (pEdge) { R.dP = now; handle_P_edge(LEFT_LANE, now); }
      if (sEdge) { R.dS = now; handle_S_edge(LEFT_LANE, now); }
    }
    R.prevS = ls; R.prevP = lp;
  }

  if (!settings.singleLaneTest) {
    LaneRuntime& R = laneRt(RIGHT_LANE);
    bool sEdge = rising_to_active(R.prevS, rs) && (now - R.dS >= DEBOUNCE_S_MS);
    bool pEdge = rising_to_active(R.prevP, rp) && (now - R.dP >= DEBOUNCE_P_MS);

    if (pEdge && sEdge) {
      R.dP = now; handle_P_edge(RIGHT_LANE, now);
      R.dS = now; handle_S_edge(RIGHT_LANE, now);
    } else {
      if (pEdge) { R.dP = now; handle_P_edge(RIGHT_LANE, now); }
      if (sEdge) { R.dS = now; handle_S_edge(RIGHT_LANE, now); }
    }
    R.prevS = rs; R.prevP = rp;
  }
}

uint8_t get_count(LaneId lane) { return race.lanes[lane].finishedCount; }
float get_time(LaneId lane, uint8_t i) { return (i < race.lanes[lane].finishedCount) ? race.lanes[lane].dogTimes[i] : 0.0f; }
bool get_fault(LaneId lane, uint8_t i) { return (i < race.lanes[lane].finishedCount) ? race.lanes[lane].dogFaults[i] : false; }
float get_start_time(LaneId lane) { return race.lanes[lane].startTimeSec; }
float get_total_time(LaneId lane) {
  float total = race.lanes[lane].startTimeSec;
  for (uint8_t i = 0; i < race.lanes[lane].finishedCount; i++) total += race.lanes[lane].dogTimes[i];
  return total;
}
unsigned long get_start_to_start_ms(LaneId lane, uint8_t i) {
  if (i >= DEF_MAX_DOGS) return 0;
  return race.lanes[lane].s2sMs[i];
}

void save_current_race() {
  SavedRace rec{};
  rec.seqStart = race.startedAt;
  rec.greenAt = race.greenAt;
  rec.leftCount = race.lanes[LEFT_LANE].finishedCount;
  rec.rightCount = race.lanes[RIGHT_LANE].finishedCount;
  rec.leftStartTime = race.lanes[LEFT_LANE].startTimeSec;
  rec.rightStartTime = race.lanes[RIGHT_LANE].startTimeSec;
  for (int i = 0; i < DEF_MAX_DOGS; i++) {
    rec.left[i] = (i < rec.leftCount) ? race.lanes[LEFT_LANE].dogTimes[i] : 0.0f;
    rec.right[i] = (i < rec.rightCount) ? race.lanes[RIGHT_LANE].dogTimes[i] : 0.0f;
    rec.leftFaults[i] = (i < rec.leftCount) ? race.lanes[LEFT_LANE].dogFaults[i] : false;
    rec.rightFaults[i] = (i < rec.rightCount) ? race.lanes[RIGHT_LANE].dogFaults[i] : false;
  }

  uint8_t head = read_head();
  write_slot(head, rec);
  head = (head + 1) % MAX_RACES_SAVED;
  write_head(head);
}

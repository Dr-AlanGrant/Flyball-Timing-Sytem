#include "Timing.h"
#include "Config.h"
#include "Settings.h"
#include "WebApi.h"
#include "Lights.h"
#include "ApiUpload.h"
#include <EEPROM.h>
#include <math.h>

/*
  Ultra-simple, order-only pass logic with 2.5s full lockout:

  - S-authoritative: each accepted S FINISHes the open dog (if any) and STARTs the next.
  - After every accepted S, we block BOTH S and P for BLOCK_BOTH_MS (2.5 s).
  - After the block ends, we look ONLY at order to judge the next S:
      * If a P occurs before that S -> legal (PS).
      * If that S arrives before any P -> early pass fault (SP).
  - Dog 1 can false start vs GREEN; Dogs 2+ are judged solely by the PS/SP order rule.
  - No post-S grace, no owed-P, no per-dog P tracking — just a single "sawP" flag between S's.
  - P-first when simultaneous in the same tick (minimizes accidental SP on tight passes).
*/

// =================== Tunables ===================
#define DEBUG_TIMING 0
#if DEBUG_TIMING
  #define DBG(...) do { Serial.printf(__VA_ARGS__); } while(0)
#else
  #define DBG(...)
#endif

// 2.5-second "no sensors at all" after every accepted S
static const uint16_t BLOCK_BOTH_MS       = 2500;

// Raw beam transitions must remain active this long before they become real
// timing events. The accepted event keeps the timestamp from the FIRST edge.
static const uint16_t SENSOR_STABLE_MS     = 10;

// End protection (UI stop)
static const unsigned long END_LOCKOUT_MS = 5000;

// Sensor polarity (1 = active HIGH when blocked)
#ifndef SENSOR_ACTIVE_HIGH
#define SENSOR_ACTIVE_HIGH 1
#endif

// GREEN estimate if not stamped yet
#ifndef COUNTDOWN_TO_GREEN_MS
#define COUNTDOWN_TO_GREEN_MS 4000
#endif

static inline bool rising_to_active(int prev, int cur) {
  if (SENSOR_ACTIVE_HIGH) return (prev == LOW && cur == HIGH);
  else                     return (prev == HIGH && cur == LOW);
}
static inline bool level_is_active(int level) {
  return SENSOR_ACTIVE_HIGH ? (level == HIGH) : (level == LOW);
}

// =============== Data structures ===============
Race race;

struct BeamFilter {
  bool pending = false;
  unsigned long firstActiveMs = 0;
  SensorFilterStats stats;
};

struct LaneRuntime {
  // last raw levels & accepted-event holdoff stamps
  int prevS = -1, prevP = -1;
  unsigned long dS = 0, dP = 0;

  // S/P lockout (both sensors blocked until this time)
  unsigned long blockBothUntil = 0;

  // simple order-only pass flag: set by P after block, cleared by next S
  bool sawPsinceBlock = false;

  // True stable-input validation. Stats intentionally survive race resets.
  BeamFilter sFilter;
  BeamFilter pFilter;
};

static LaneRuntime LRT[2];
static inline LaneRuntime& laneRt(LaneId lane) { return LRT[(int)lane]; }

// Helpers
static int current_open_dog(const LaneData& L) {
  // Accepted S events are strictly sequential. If more dogs have been
  // started than finished, finishedCount is the currently open dog index.
  return (L.finishedCount < L.nextDogToStart) ? (int)L.finishedCount : -1;
}
static void rt_clear_lane(LaneRuntime& R) {
  R.prevS = R.prevP = -1;
  R.dS = R.dP = 0;
  R.blockBothUntil = 0;
  R.sawPsinceBlock = false;
  R.sFilter.pending = false;
  R.sFilter.firstActiveMs = 0;
  R.pFilter.pending = false;
  R.pFilter.firstActiveMs = 0;
}

// ======= Winner helpers =======
static float lane_total_time_if_valid(LaneId lane) {
  const float t = get_total_time(lane);
  const uint8_t n = race.lanes[lane].finishedCount;
  return (n > 0 && t > 0.0f) ? t : 0.0f;
}

// returns -1 none/tie, 0 left, 1 right
static int8_t compute_winner() {
  const float Lt = lane_total_time_if_valid(LEFT_LANE);
  const float Rt = lane_total_time_if_valid(RIGHT_LANE);

  // Only one side has a valid total
  if (Lt > 0.0f && Rt <= 0.0f) return 0;
  if (Rt > 0.0f && Lt <= 0.0f) return 1;

  // Both sides have valid totals: fastest wins (ignore faults)
  if (Lt > 0.0f && Rt > 0.0f) {
    const float eps = 0.0005f; // 0.5 ms tie window
    if (fabsf(Lt - Rt) < eps) return -1;
    return (Lt < Rt) ? 0 : 1;
  }

  // Neither side produced a usable total
  return -1;
}

// ========== EEPROM bookkeeping ==========
static const int EE_MAGIC_ADDR = 0;
static const uint32_t EE_MAGIC = 0xF17BA11;
static const int EE_HEAD_ADDR = EE_MAGIC_ADDR + sizeof(EE_MAGIC);
static const int EE_SLOT_SIZE = sizeof(SavedRace);
static const int EE_SLOTS_ADDR = EE_HEAD_ADDR + sizeof(uint8_t);

static uint8_t read_head() { uint8_t h; EEPROM.get(EE_HEAD_ADDR, h); return (h < MAX_RACES_SAVED) ? h : 0; }
static void write_head(uint8_t h) { EEPROM.put(EE_HEAD_ADDR, h); EEPROM.commit(); }
static void write_slot(uint8_t slot, const SavedRace& r) { EEPROM.put(EE_SLOTS_ADDR + slot * EE_SLOT_SIZE, r); EEPROM.commit(); }
static void read_slot(uint8_t slot, SavedRace& r) { EEPROM.get(EE_SLOTS_ADDR + slot * EE_SLOT_SIZE, r); }

// Tiny helpers for saved races (used by Web API)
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

// ========= Acceptors =========
static bool accept_start(LaneId lane, int idx, unsigned long tS) {
  LaneData& L = race.lanes[lane];
  LaneRuntime& R = laneRt(lane);

  if (idx >= (int)settings.maxDogs) {
    DBG("[lane %d] IGN start idx=%d >= maxDogs=%u\n", lane, idx+1, settings.maxDogs);
    return false;
  }

  L.startMs[idx] = tS;
  L.nextDogToStart = idx + 1;

  R.blockBothUntil = tS + BLOCK_BOTH_MS;
  R.sawPsinceBlock = false;    // new cycle begins; look for P before next S

  if (idx == 0) {
    unsigned long greenRef = (race.greenAt > 0)
        ? race.greenAt
        : (race.startedAt > 0 ? race.startedAt + COUNTDOWN_TO_GREEN_MS : tS);

    long delta = (long)tS - (long)greenRef;
    L.startTimeSec = (float)delta / 1000.0f;

    if (delta < 0) {
      L.dogFaults[0] = true;
      lights_fault_flash((uint8_t)lane);
      ws_broadcast_live();
      DBG("[lane %d] FALSE START d1 @%lu vs greenRef=%lu (%.3fs early)\n",
          lane, tS, greenRef, L.startTimeSec);
    }
  }

  if (race.state == RS_GREEN) {
    race.state = RS_RUNNING;
    ws_broadcast_live();
    DBG("[lane %d] -> RUNNING\n", lane);
  }

  DBG("[lane %d] START d%d @%lu [block both -> %lu]\n",
      lane, idx+1, tS, R.blockBothUntil);
  return true;
}

static void accept_finish(LaneId lane, int idx, unsigned long tS) {
  LaneData& L = race.lanes[lane];

  L.finishedCount = max(L.finishedCount, (uint8_t)(idx + 1));
  L.dogTimes[idx] = (float)((long)tS - (long)L.startMs[idx]) / 1000.0f;

  ws_broadcast_live();
  DBG("[lane %d] FINISH d%d @%lu t=%.3f\n", lane, idx+1, tS, L.dogTimes[idx]);
}

// ========= Core handlers =========
static void handle_S_edge(LaneId lane, unsigned long tS) {
  LaneData& L = race.lanes[lane];
  LaneRuntime& R = laneRt(lane);

  if (tS < R.blockBothUntil) {
    DBG("[lane %d] S during 2.5s block ignored @%lu (until %lu)\n", lane, tS, R.blockBothUntil);
    return;
  }

  // Finish current dog (if any)
  int cur = current_open_dog(L);
  if (cur >= 0) accept_finish(lane, cur, tS);

  // Decide early/clean for the dog we're about to start
  int n = L.nextDogToStart;
  bool early = false;
  if (n > 0) {
    // If we have not seen a P since the last accepted S, this S is an SP -> early
    early = !R.sawPsinceBlock;
  }

  // Start the next dog (and start a new 3s block / reset P flag)
  bool accepted = accept_start(lane, n, tS);
  if (!accepted) return;

  if (early) {
    LaneData& L2 = race.lanes[lane];
    L2.dogFaults[n] = true;
    lights_fault_flash((uint8_t)lane);
    ws_broadcast_live();
    DBG("[lane %d] EARLY PASS on d%d (SP)\n", lane, n+1);
  }
}

static void handle_P_edge(LaneId lane, unsigned long tP) {
  LaneRuntime& R = laneRt(lane);

  // Ignore any P during 3s lockout
  if (tP < R.blockBothUntil) {
    DBG("[lane %d] P during 3s block ignored @%lu (until %lu)\n", lane, tP, R.blockBothUntil);
    return;
  }

  // P seen in this cycle; this will legalize the next S (PS)
  if (!R.sawPsinceBlock) {
    R.sawPsinceBlock = true;
    DBG("[lane %d] P recorded (will legalize next S)\n", lane);
  } else {
    DBG("[lane %d] P already seen for this cycle (ignored extra)\n", lane);
  }
}

// ============== Public API ==============
void timing_begin() {
  EEPROM.begin(EE_SLOTS_ADDR + (MAX_RACES_SAVED * EE_SLOT_SIZE));
  uint32_t magic = 0; EEPROM.get(EE_MAGIC_ADDR, magic);
  if (magic != EE_MAGIC) {
    EEPROM.put(EE_MAGIC_ADDR, EE_MAGIC);
    write_head(0);
    SavedRace blank{}; for (int i = 0; i < MAX_RACES_SAVED; i++) write_slot(i, blank);
  }

  if (settings.maxDogs == 0 || settings.maxDogs > DEF_MAX_DOGS) settings.maxDogs = DEF_MAX_DOGS;
  DBG("[begin] maxDogs=%u singleLane=%d\n", settings.maxDogs, settings.singleLaneTest);
  timing_reset_current();
}

void timing_reset_current() {
  race = Race{};
  race.state = RS_IDLE;
  race.winner = -1;          // clear winner

  for (int i = 0; i < 2; ++i) {
    rt_clear_lane(LRT[i]);
    LRT[i].prevS = digitalRead(i==0 ? START_LEFT_PIN  : START_RIGHT_PIN);
    LRT[i].prevP = digitalRead(i==0 ? EARLY_LEFT_PIN  : EARLY_RIGHT_PIN);
  }

  lights_set_winner(-1);     // turn off any sticky winner indicator
  DBG("[reset] state=IDLE\n");
}

void timing_start() {
  timing_reset_current();
  race.state = RS_COUNTDOWN;
  race.startedAt = millis();
  DBG("[start] COUNTDOWN @%lu\n", race.startedAt);
}

void timing_end() {
  if (race.startedAt == 0) {
    DBG("[end] Ignored: never started\n");
    return;
  }
  if (millis() - race.startedAt < END_LOCKOUT_MS) {
    DBG("[end] Ignored (lockout) %lu ms\n", millis() - race.startedAt);
    return;
  }

  race.state = RS_ENDED;

  // Decide and display winner BEFORE saving/broadcast so UI sees it immediately.
  race.winner = compute_winner();
  lights_set_winner(race.winner);

  save_current_race();
  apiupload_queue_final();  // persistent queue only; network POST happens on Core 0
  lights_show_ended();
  ws_broadcast_live();
  DBG("[end] ENDED winner=%d\n", (int)race.winner);
}

static bool validate_beam(BeamFilter& F,
                          int prevLevel,
                          int currentLevel,
                          unsigned long now,
                          unsigned long lastAcceptedMs,
                          uint16_t retriggerHoldoffMs,
                          unsigned long& eventMs) {
  const bool rawEdge = rising_to_active(prevLevel, currentLevel);

  if (rawEdge) {
    ++F.stats.rawEdges;

    // Preserve the existing configurable retrigger holdoff, but do not let a
    // suppressed transition become a delayed event after the holdoff expires.
    if (now - lastAcceptedMs < retriggerHoldoffMs) {
      ++F.stats.holdoffSuppressed;
    } else if (!F.pending) {
      F.pending = true;
      F.firstActiveMs = now;
    }
  }

  if (!F.pending) return false;

  if (!level_is_active(currentLevel)) {
    // The beam returned clear before the validation window completed.
    ++F.stats.rejectedGlitches;
    F.pending = false;
    F.firstActiveMs = 0;
    return false;
  }

  if (now - F.firstActiveMs < SENSOR_STABLE_MS) return false;

  // Confirmed real event. Keep the timestamp from the original raw edge so
  // validation adds no timing offset to the race result.
  eventMs = F.firstActiveMs;
  ++F.stats.acceptedEdges;
  F.pending = false;
  F.firstActiveMs = 0;
  return true;
}

static void process_lane_inputs(LaneId lane, int sLevel, int pLevel, unsigned long now) {
  LaneRuntime& R = laneRt(lane);

  // The 2.5-second blind window is still a TRUE blind window. Raw activity
  // during it is discarded and cannot leave a pending validation behind.
  if (now < R.blockBothUntil) {
    R.sFilter.pending = false;
    R.pFilter.pending = false;
    R.prevS = sLevel;
    R.prevP = pLevel;
    return;
  }

  const uint16_t dbS = settings.debounceStart;
  const uint16_t dbP = settings.debounceEarly;

  unsigned long pEventMs = 0;
  unsigned long sEventMs = 0;

  const bool pAccepted = validate_beam(R.pFilter, R.prevP, pLevel, now,
                                       R.dP, dbP, pEventMs);
  const bool sAccepted = validate_beam(R.sFilter, R.prevS, sLevel, now,
                                       R.dS, dbS, sEventMs);

  // Judge order from the ORIGINAL edge timestamps, not from when the
  // 10 ms validation completes. Exact ties keep the existing PASS-first bias.
  if (pAccepted && sAccepted) {
    if (pEventMs <= sEventMs) {
      R.dP = pEventMs;
      handle_P_edge(lane, pEventMs);
      R.dS = sEventMs;
      handle_S_edge(lane, sEventMs);
    } else {
      R.dS = sEventMs;
      handle_S_edge(lane, sEventMs);
      R.dP = pEventMs;
      handle_P_edge(lane, pEventMs);
    }
  } else if (pAccepted) {
    R.dP = pEventMs;
    handle_P_edge(lane, pEventMs);
  } else if (sAccepted) {
    R.dS = sEventMs;
    handle_S_edge(lane, sEventMs);
  }

  R.prevS = sLevel;
  R.prevP = pLevel;
}

void timing_tick_inputs() {
  if (race.state == RS_IDLE || race.state == RS_ENDED) return;

  // Lights.cpp stamps GREEN precisely. This fallback keeps state coherent if
  // greenAt is stamped between timing ticks.
  if (race.state == RS_COUNTDOWN && race.greenAt > 0) {
    race.state = RS_GREEN;
    ws_broadcast_live();
    DBG("[tick] -> GREEN @%lu\n", race.greenAt);
  }

  const unsigned long now = millis();

  process_lane_inputs(LEFT_LANE,
                      digitalRead(START_LEFT_PIN),
                      digitalRead(EARLY_LEFT_PIN),
                      now);

  if (!settings.singleLaneTest) {
    process_lane_inputs(RIGHT_LANE,
                        digitalRead(START_RIGHT_PIN),
                        digitalRead(EARLY_RIGHT_PIN),
                        now);
  }
}

// ========= Accessors / persistence =========
uint8_t get_count(LaneId lane) { return race.lanes[lane].finishedCount; }
float get_time(LaneId lane, uint8_t i) { return (i < race.lanes[lane].finishedCount) ? race.lanes[lane].dogTimes[i] : 0.0f; }
bool get_fault(LaneId lane, uint8_t i) { return (i < race.lanes[lane].finishedCount) ? race.lanes[lane].dogFaults[i] : false; }
float get_start_time(LaneId lane) { return race.lanes[lane].startTimeSec; }
float get_total_time(LaneId lane) {
  float total = race.lanes[lane].startTimeSec;
  for (uint8_t i = 0; i < race.lanes[lane].finishedCount; i++) total += race.lanes[lane].dogTimes[i];
  return total;
}

SensorFilterStats timing_get_filter_stats(LaneId lane, bool passBeam) {
  const LaneRuntime& R = laneRt(lane);
  return passBeam ? R.pFilter.stats : R.sFilter.stats;
}

uint16_t timing_sensor_filter_ms() {
  return SENSOR_STABLE_MS;
}

void save_current_race() {
  SavedRace rec{};
  rec.seqStart = race.startedAt;
  rec.greenAt  = race.greenAt;
  rec.leftCount  = race.lanes[LEFT_LANE].finishedCount;
  rec.rightCount = race.lanes[RIGHT_LANE].finishedCount;
  rec.leftStartTime  = race.lanes[LEFT_LANE].startTimeSec;
  rec.rightStartTime = race.lanes[RIGHT_LANE].startTimeSec;
  for (int i = 0; i < DEF_MAX_DOGS; i++) {
    rec.left[i]  = (i < rec.leftCount)  ? race.lanes[LEFT_LANE].dogTimes[i]  : 0.0f;
    rec.right[i] = (i < rec.rightCount) ? race.lanes[RIGHT_LANE].dogTimes[i] : 0.0f;
    rec.leftFaults[i]  = (i < rec.leftCount)  ? race.lanes[LEFT_LANE].dogFaults[i]  : false;
    rec.rightFaults[i] = (i < rec.rightCount) ? race.lanes[RIGHT_LANE].dogFaults[i] : false;
  }
  // (Optional) if you later add winner to SavedRace, set it here:
  // rec.winner = race.winner;

  uint8_t head = read_head();
  write_slot(head, rec);
  head = (head + 1) % MAX_RACES_SAVED;
  write_head(head);
}

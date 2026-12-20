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
  - P-first when timestamps are identical (minimizes accidental SP on tight passes).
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
static const int64_t END_LOCKOUT_MS = 5000;


#include <esp_timer.h>
#include <freertos/semphr.h>
Race race;

// Only task code touches scoring state. Interrupts append to a bounded queue.
static SemaphoreHandle_t raceMutex;
struct RaceGuard {
  RaceGuard() { xSemaphoreTake(raceMutex, portMAX_DELAY); }
  ~RaceGuard() { xSemaphoreGive(raceMutex); }
};
struct Edge { int64_t us; uint8_t lane, beam; bool active; };
static Edge fifo[128];
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t rd, wr;
static bool armed;
static uint32_t drops;
int64_t IRAM_ATTR timing_capture(uint8_t lane, uint8_t beam, bool active) {
  portENTER_CRITICAL_ISR(&mux);
  const int64_t us = esp_timer_get_time();
  if (armed) {
    uint8_t next = (wr + 1) & 127;
    if (next == rd) ++drops;
    else {
      fifo[wr] = {us, lane, beam, active};
      wr = next;
    }
  }
  portEXIT_CRITICAL_ISR(&mux);
  return us;
}
uint32_t timing_drops() {
  portENTER_CRITICAL(&mux);
  uint32_t n = drops;
  portEXIT_CRITICAL(&mux);
  return n;
}

struct Beam {
  int64_t pending = 0, last = 0;
  SensorFilterStats stats;
};
struct LaneRuntime {
  Beam beam[2];
  int64_t unblock = 0, start = 0, first = 0;
  bool sawPsinceBlock = false;
};
static LaneRuntime LRT[2];
static int64_t greenUs, startUs;
static bool invalid;

// Keep the most recent 192 decisions until the next start, including after reset.
struct Record { int64_t us; const char* reason; int lane; };
static Record history[192];
static uint32_t countRows, lastDrops;
static void record(int64_t us, int lane, const char* reason) {
  history[countRows++ % 192] = {us,reason,lane};
}
void timing_csv(WebServer& out) {
  // Copy under the mutex so a slow download cannot delay the next start.
  static Record copy[192];
  uint32_t n, total, lost;
  int64_t origin;
  {
    RaceGuard lock;
    if (race.state != RS_IDLE && race.state != RS_ENDED) n = 0;
    else {
      total = countRows;
      n = total > 192 ? 192 : total;
      origin = greenUs ? greenUs : startUs;
      lost = lastDrops;
      for (uint32_t i=0;i<n;i++) copy[i]=history[(total-n+i)%192];
    }
  }
  if (!n) { out.send(409,"text/plain","End a race first"); return; }
  out.setContentLength(CONTENT_LENGTH_UNKNOWN);
  out.send(200,"text/csv","");
  out.sendContent("row,boot_us,relative_us,lane,event,scoring_drops\n");
  char buf[128];
  for (uint32_t i=0;i<n;i++) {
    const Record& r = copy[i];
    snprintf(buf,sizeof(buf),"%lu,%lld,%lld,%s,%s,%lu\n",
      (unsigned long)(total-n+i+1),(long long)r.us,(long long)(r.us-origin),
      r.lane<0?"both":r.lane?"right":"left",r.reason,(unsigned long)lost);
    out.sendContent(buf);
  }
  out.sendContent("");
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


void timing_green() {
  const int64_t stamp = esp_timer_get_time();
  RaceGuard lock;
  if (race.state != RS_COUNTDOWN) return;
  greenUs = stamp;
  race.greenAt = (uint32_t)(stamp/1000);
  race.state = RS_GREEN;
  record(stamp,-1,"green");
  for (int lane=0;lane<2;lane++) {
    if (LRT[lane].first) {
      race.lanes[lane].startTimeSec = (LRT[lane].first-stamp)/1e6f;
      race.state = RS_RUNNING;
    }
  }
  ws_broadcast_live();
}

static void accept(int lane, int beam, int64_t us) {
  LaneRuntime& r = LRT[lane];
  LaneData& l = race.lanes[lane];
  if (beam) {
    r.sawPsinceBlock = true;
    record(us,lane,"P accepted");
    return;
  }
  const int n = l.nextDogToStart;
  if (l.finishedCount < n) {
    l.dogTimes[l.finishedCount++] = (us-r.start)/1e6f;
  }
  if (n >= settings.maxDogs || n >= DEF_MAX_DOGS) {
    record(us,lane,"S limit");
    ws_broadcast_live();
    return;
  }
  r.start = us;
  l.startMs[n] = (uint32_t)(us/1000);
  l.nextDogToStart++;
  if (!n) {
    r.first = us;
    // Until green arrives this is provisional. Reconcile at actual driver return.
    l.startTimeSec = (us-(greenUs ? greenUs : startUs+4000000))/1e6f;
  }
  bool fault = n ? !r.sawPsinceBlock : (!greenUs || us < greenUs);
  l.dogFaults[n] = fault;
  if (fault) lights_fault_flash(lane);
  record(us,lane,fault ? (n ? "S early pass" : "S false start") : "S clean");
  r.unblock = us + BLOCK_BOTH_MS*1000LL;
  r.sawPsinceBlock = false;
  if (race.state == RS_GREEN) race.state = RS_RUNNING;
  ws_broadcast_live();
}

// All deadlines have the same offset. Validate in first-edge order before
// applying each queued transition, even when several pulses arrived during LEDs.
static void advanceLane(int lane, int64_t now) {
  LaneRuntime& r = LRT[lane];
  for (;;) {
    int64_t s=r.beam[0].pending, p=r.beam[1].pending;
    int b = p && (!s || p<=s); // exact ties favor PASS
    Beam& f = r.beam[b];
    int64_t t = f.pending;
    if (!t || now-t < SENSOR_STABLE_MS*1000LL) return;
    f.pending = 0;
    if (t < r.unblock) { record(t,lane,b?"P blocked":"S blocked"); continue; }
    ++f.stats.acceptedEdges;
    f.last = t;
    accept(lane,b,t);
  }
}
static void process(const Edge& e) {
  if (e.lane && settings.singleLaneTest) return;
  advanceLane(e.lane,e.us);
  LaneRuntime& r = LRT[e.lane];
  Beam& f = r.beam[e.beam];
  if (!e.active) {
    if (f.pending) {
      ++f.stats.rejectedGlitches;
      record(f.pending,e.lane,e.beam?"P glitch":"S glitch");
      f.pending = 0;
    }
    record(e.us,e.lane,e.beam?"P clear":"S clear");
    return;
  }
  ++f.stats.rawEdges;
  if (e.us < r.unblock) {
    record(e.us,e.lane,e.beam?"P blocked":"S blocked");
    return;
  }
  int64_t hold = (e.beam ? settings.debounceEarly : settings.debounceStart)*1000LL;
  if (f.last && e.us-f.last < hold) {
    ++f.stats.holdoffSuppressed;
    record(e.us,e.lane,e.beam?"P debounce":"S debounce");
  } else if (!f.pending) f.pending = e.us;
}

static void drain(bool ending) {
  // Snapshot the cutoff and producer index together. Never validate beyond
  // an unseen queued clear. Limit each pass to one queue worth of work.
  portENTER_CRITICAL(&mux);
  if (ending) armed = false;
  uint8_t stop = wr;
  int64_t now = esp_timer_get_time();
  lastDrops = drops;
  portEXIT_CRITICAL(&mux);
  if (lastDrops && !invalid) {
    invalid = true;
    record(now,-1,"INVALID overflow");
    lights_fault_flash(0);
    lights_fault_flash(1);
    Serial.println("[TIMING] Queue overflow. Discard run and reset.");
  }
  if (invalid) return;
  while (rd != stop) {
    portENTER_CRITICAL(&mux);
    Edge e = fifo[rd];
    rd = (rd+1)&127;
    portEXIT_CRITICAL(&mux);
    process(e);
  }
  for (int lane=0;lane<2;lane++) advanceLane(lane,now);
}

// ============== Public API ==============
void timing_begin() {
  raceMutex = xSemaphoreCreateMutex();
  if (!raceMutex) abort();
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


static void resetUnlocked() {
  portENTER_CRITICAL(&mux);
  armed = false;
  rd = wr = 0;
  portEXIT_CRITICAL(&mux);
  race = Race{};
  for (auto& r : LRT) {
    r.unblock = r.start = r.first = 0;
    r.sawPsinceBlock = false;
    for (auto& b : r.beam) b.pending = b.last = 0;
  }
  lights_set_winner(-1);
}
void timing_reset_current() {
  RaceGuard lock;
  resetUnlocked();
}
void timing_start() {
  RaceGuard lock;
  if (race.state != RS_IDLE) return;
  resetUnlocked();
  invalid = false;
  countRows = lastDrops = greenUs = 0;
  portENTER_CRITICAL(&mux);
  drops = 0;
  startUs = esp_timer_get_time();
  armed = true;
  portEXIT_CRITICAL(&mux);
  race.startedAt = (uint32_t)(startUs/1000);
  race.state = RS_COUNTDOWN;
  record(startUs,-1,"countdown");
}
void timing_end() {
  RaceGuard lock;
  if (race.state == RS_IDLE || race.state == RS_ENDED ||
      esp_timer_get_time()-startUs < END_LOCKOUT_MS*1000LL) return;
  drain(true);
  race.state = RS_ENDED;
  record(esp_timer_get_time(),-1,invalid?"INVALID end":"end");
  race.winner = invalid ? -1 : compute_winner();
  lights_set_winner(race.winner);
  if (!invalid) {
    save_current_race();
    apiupload_queue_final();
  }
  lights_show_ended();
  ws_broadcast_live();
}
void timing_tick_inputs() {
  RaceGuard lock;
  if (race.state != RS_IDLE && race.state != RS_ENDED) drain(false);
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
  RaceGuard lock;
  return LRT[lane].beam[passBeam].stats;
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

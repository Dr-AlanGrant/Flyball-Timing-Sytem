#ifndef TIMING_H
#define TIMING_H

#include <Arduino.h>
#include "Config.h"

// ===== Types =====
enum RaceState : uint8_t {
  RS_IDLE = 0,
  RS_COUNTDOWN,
  RS_GREEN,
  RS_RUNNING,
  RS_ENDED
};

enum LaneId : uint8_t {
  LEFT_LANE  = 0,
  RIGHT_LANE = 1
};

struct LaneData {
  // Accepted S timestamp for each started dog. The next accepted S finishes
  // the currently open dog and starts the next one.
  unsigned long startMs[DEF_MAX_DOGS] = {0};

  // Derived race data
  float dogTimes[DEF_MAX_DOGS] = {0};
  bool  dogFaults[DEF_MAX_DOGS] = {0};

  // Sequential counters are enough to identify the open dog; separate
  // started[] / finished[] arrays are unnecessary.
  uint8_t nextDogToStart = 0;
  uint8_t finishedCount  = 0;

  // Dog 1 start relative to GREEN (negative = false start)
  float startTimeSec = 0.0f;
};

struct Race {
  RaceState     state     = RS_IDLE;
  unsigned long startedAt = 0;
  unsigned long greenAt   = 0;
  LaneData      lanes[2];
  int8_t        winner    = -1;   // -1 none/tie, 0 left, 1 right
};

struct SensorFilterStats {
  uint32_t rawEdges = 0;
  uint32_t acceptedEdges = 0;
  uint32_t rejectedGlitches = 0;
  uint32_t holdoffSuppressed = 0;
};

struct SavedRace {
  unsigned long seqStart   = 0;
  unsigned long greenAt    = 0;
  uint8_t       leftCount  = 0;
  uint8_t       rightCount = 0;
  float         leftStartTime  = 0.0f;
  float         rightStartTime = 0.0f;
  float         left[DEF_MAX_DOGS]  = {0};
  float         right[DEF_MAX_DOGS] = {0};
  bool          leftFaults[DEF_MAX_DOGS]  = {0};
  bool          rightFaults[DEF_MAX_DOGS] = {0};
};

extern Race race;

// Lifecycle / timing
void timing_begin();
void timing_reset_current();
void timing_start();
void timing_end();
void timing_tick_inputs();

// Live queries
uint8_t get_count(LaneId lane);
float   get_time(LaneId lane, uint8_t i);
bool    get_fault(LaneId lane, uint8_t i);
float   get_start_time(LaneId lane);
float   get_total_time(LaneId lane);

// Sensor input filter diagnostics. "passBeam" false=START, true=PASS.
SensorFilterStats timing_get_filter_stats(LaneId lane, bool passBeam);
uint16_t timing_sensor_filter_ms();

// Persistence
void    save_current_race();
uint8_t timing_saved_count();
bool    timing_get_saved(uint8_t idxFromNewest, SavedRace& out);

class WebServer;
int64_t IRAM_ATTR timing_capture(uint8_t lane, uint8_t beam, bool active);
void timing_green();
uint32_t timing_drops();
void timing_csv(WebServer& server);
#endif // TIMING_H

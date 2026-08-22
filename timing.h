#ifndef TIMING_H
#define TIMING_H

#include <Arduino.h>
#include <EEPROM.h>
#include "Config.h"

// Forward decl for settings (provided by Settings.h in project)
struct Settings;
extern Settings settings;

// ===== Constants =====
#ifndef DEF_MAX_DOGS
#define DEF_MAX_DOGS 10
#endif

#define MAX_RACES_SAVED 40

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
  // Raw event stamps
  unsigned long startMs   [DEF_MAX_DOGS] = {0};  // S timestamps for each dog
  unsigned long returnMs  [DEF_MAX_DOGS] = {0};  // R timestamps for each dog
  unsigned long s2sMs     [DEF_MAX_DOGS] = {0};  // start-to-start gaps (i>=1)

  // Derived
  float         dogTimes  [DEF_MAX_DOGS] = {0};  // (return - start) per dog in seconds
  bool          dogFaults [DEF_MAX_DOGS] = {0};  // sticky faults
  bool          provisionalFault[DEF_MAX_DOGS] = {0}; // cleared when pass verified
  bool          started   [DEF_MAX_DOGS] = {0};
  bool          finished  [DEF_MAX_DOGS] = {0};

  // Counters
  uint8_t       nextDogToStart = 0;  // next index to start
  uint8_t       finishedCount  = 0;  // how many dogs have finished

  // Debounce helpers (ms)
  unsigned long lastStartTrig  = 0;
  unsigned long lastReturnTrig = 0;

  // Optional per-lane labels/totals
  float         startTimeSec   = 0.0f;
};

struct Race {
  RaceState     state     = RS_IDLE;
  unsigned long startedAt = 0;        // sequence start (countdown)
  unsigned long greenAt   = 0;        // exact GREEN moment (optional)
  LaneData      lanes[2];

  int8_t        winner    = -1;   // -1 none, 0 left, 1 right  <-- NEW
};

// What we store per race in EEPROM (kept compact)
struct SavedRace {
  unsigned long seqStart   = 0;
  unsigned long greenAt    = 0;
  uint8_t       leftCount  = 0;
  uint8_t       rightCount = 0;
  float         leftStartTime  = 0.0f;
  float         rightStartTime = 0.0f;
  float         left    [DEF_MAX_DOGS] = {0};
  float         right   [DEF_MAX_DOGS] = {0};
  bool          leftFaults [DEF_MAX_DOGS] = {0};
  bool          rightFaults[DEF_MAX_DOGS] = {0};
};

// ===== Globals =====
extern Race race;

// ===== API =====
void timing_begin();
void timing_reset_current();
void timing_start();
void timing_end();
void api_handle_idle();

// main poller: call often from loop() / task
void timing_tick_inputs();

// queries
uint8_t get_count(LaneId lane);
float   get_time (LaneId lane, uint8_t i);
bool    get_fault(LaneId lane, uint8_t i);
float   get_start_time(LaneId lane);
float   get_total_time(LaneId lane);

// new: get start-to-start (ms) for dog i (i>=1). 0 if unavailable.
unsigned long get_start_to_start_ms(LaneId lane, uint8_t i);

// persistence
void      save_current_race();
SavedRace eeprom_read(uint8_t indexFromNewest);

// ===== Saved-races enumeration (used by Web API/UI) =====
uint8_t timing_saved_count();
// 0 = newest, 1 = previous, etc.
bool    timing_get_saved(uint8_t idxFromNewest, SavedRace& out);

#endif // TIMING_H

#ifndef TIMING_H
#define TIMING_H

#include <Arduino.h>
#include <EEPROM.h>
#include "Config.h"

struct Settings;
extern Settings settings;

#ifndef DEF_MAX_DOGS
#define DEF_MAX_DOGS 10
#endif

#define MAX_RACES_SAVED 40

enum RaceState : uint8_t {
  RS_IDLE = 0,
  RS_COUNTDOWN,
  RS_GREEN,
  RS_RUNNING,
  RS_ENDED
};

enum LaneId : uint8_t {
  LEFT_LANE = 0,
  RIGHT_LANE = 1
};

struct LaneData {
  unsigned long startMs[DEF_MAX_DOGS] = {0};
  unsigned long returnMs[DEF_MAX_DOGS] = {0};
  unsigned long s2sMs[DEF_MAX_DOGS] = {0};
  float dogTimes[DEF_MAX_DOGS] = {0};
  bool dogFaults[DEF_MAX_DOGS] = {0};
  bool provisionalFault[DEF_MAX_DOGS] = {0};
  bool started[DEF_MAX_DOGS] = {0};
  bool finished[DEF_MAX_DOGS] = {0};
  uint8_t nextDogToStart = 0;
  uint8_t finishedCount = 0;
  unsigned long lastStartTrig = 0;
  unsigned long lastReturnTrig = 0;
  float startTimeSec = 0.0f;
};

struct Race {
  RaceState state = RS_IDLE;
  unsigned long startedAt = 0;
  unsigned long greenAt = 0;
  LaneData lanes[2];
  int8_t winner = -1;
};

struct SavedRace {
  unsigned long seqStart = 0;
  unsigned long greenAt = 0;
  uint8_t leftCount = 0;
  uint8_t rightCount = 0;
  float leftStartTime = 0.0f;
  float rightStartTime = 0.0f;
  float left[DEF_MAX_DOGS] = {0};
  float right[DEF_MAX_DOGS] = {0};
  bool leftFaults[DEF_MAX_DOGS] = {0};
  bool rightFaults[DEF_MAX_DOGS] = {0};
};

extern Race race;

void timing_begin();
void timing_reset_current();
void timing_start();
void timing_end();
void api_handle_idle();
void timing_tick_inputs();
uint8_t get_count(LaneId lane);
float get_time(LaneId lane, uint8_t i);
bool get_fault(LaneId lane, uint8_t i);
float get_start_time(LaneId lane);
float get_total_time(LaneId lane);
unsigned long get_start_to_start_ms(LaneId lane, uint8_t i);
void save_current_race();
SavedRace eeprom_read(uint8_t indexFromNewest);
uint8_t timing_saved_count();
bool timing_get_saved(uint8_t idxFromNewest, SavedRace& out);

#endif

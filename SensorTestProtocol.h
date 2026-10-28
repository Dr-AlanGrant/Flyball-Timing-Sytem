#pragma once
#include <Arduino.h>

// Experiment-only UDP protocol. Keep the definition in SensorNode.ino identical.
// All timestamps use ESP-IDF esp_timer_get_time(): signed microseconds since boot.
// Node-corrected timestamps are on the MASTER's monotonic clock domain.
// No wall clock, Internet service, or sensor timing change is required.
static constexpr uint32_t FBTEST_MAGIC = 0x31544246UL; // "FBT1"
static constexpr uint8_t FBTEST_VERSION = 1;
static constexpr uint16_t FBTEST_MASTER_PORT = 39321;
static constexpr uint16_t FBTEST_NODE_PORT = 39322;
enum : uint8_t { FBTEST_SYNC_REQUEST=1, FBTEST_SYNC_REPLY=2,
                 FBTEST_EVENT=3, FBTEST_MODE=4, FBTEST_MODE_ACK=5 };
enum : uint8_t { FBTEST_START=0, FBTEST_PASS=1 };
enum : uint8_t { FBTEST_READY=0, FBTEST_ACTIVE=1 };

#pragma pack(push,1)
struct FbTestPacket {
  uint32_t magic = FBTEST_MAGIC;
  uint8_t version = FBTEST_VERSION;
  uint8_t type = 0;
  uint8_t sensor = 0;          // START/PASS for events; READY/ACTIVE for MODE
  uint8_t reserved = 0;
  uint32_t sequence = 0;      // Event number or sync request number
  uint32_t run = 0;           // Master race session number
  int64_t t1 = 0;             // Sync: node send; EVENT: node event time (raw)
  int64_t t2 = 0;             // Sync: master receive; EVENT: corrected event time
  int64_t t3 = 0;             // Sync: master reply timestamp
  int64_t offsetUs = 0;       // Applied master - node clock offset for EVENT
  int32_t syncRttUs = -1;     // Best measured round-trip time
  uint32_t syncAgeMs = 0xFFFFFFFFUL;
};
#pragma pack(pop)
static_assert(sizeof(FbTestPacket) == 56, "Protocol packing changed");
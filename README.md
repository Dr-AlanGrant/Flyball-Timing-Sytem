# Flyball Timing System

ESP32-based flyball timing and light-tree controller.

## Current test version

**1.6.3** is the current development/test candidate on `main`.

### 1.6.3 fixes and cleanup

- Fixed the queued start-light regression introduced in 1.6.2. A queued `START_SEQUENCE` can begin after `timing_start()` transitions the race from `IDLE` to `COUNTDOWN`.
- Corrected the firmware version reported by settings/API to `1.6.3`.
- Timing/buttons/sensors/lights run on Core 1; HTTP/WebSocket/OTA run on Core 0.
- Removed high-frequency raw button Serial logging from earlier builds.
- Reduced idle/ended LED load: the 200-pixel WS2812 chain refreshes only when the displayed state actually changes instead of every ~1 ms timing tick.
- WebSocket sends stay on Core 0; Core 1 only requests a UI push.
- FastLED power/brightness configuration is cached instead of being reapplied every timing tick.
- Removed the now-redundant FastLED mutex because all LED drawing is serialized on Core 1 through the light command queue.
- Simplified the lane timing state by removing unused/provisional fault state, duplicate started/finished arrays, unused return/S2S storage, and redundant timing guards.
- Preserved the intended exchange rule: after each accepted S, both sensors are ignored for 3.0 seconds; after that window, P-before-S is clean and S-before-P is an early-pass fault. Dog 1 is judged against GREEN.
- P is processed before S if both edges are detected in the same scheduler tick, reducing false faults on extremely tight exchanges.
- S/P debounce now uses the saved Settings values instead of hard-coded timing constants.
- The Settings page now really loads/saves power, brightness, S debounce, P debounce, button debounce, and single-lane test mode.
- Changing non-Wi-Fi settings no longer forces the ESP32 to re-run its saved-network STA connection attempts.
- Added a sunlight-friendly Light Mode toggle; the choice is remembered per browser/tablet.
- Removed the decorative background image so both themes use solid backgrounds for better outdoor readability and less flash/web overhead.
- Normalized header filename capitalization for case-sensitive builds.

## Branch policy

- `main`: current 1.6.3 test candidate.
- `legacy-v1.3.5`: preserved copy of the original GitHub state.
- Other older development/import branches are historical and should not be used for flashing.

## Arduino build partition requirement

This firmware uses the repository's `partitions.csv` custom 4 MB layout with two 1.5 MB OTA application slots. The file must remain in the same sketch folder as `Flyballtimer1_6_5.ino`.

A correct compile should report a maximum application size of approximately **1,572,864 bytes**. If Arduino reports **1,310,720 bytes**, it is using the default partition layout instead of this repository's custom table.

## Before race use

1. Compile and flash the sketch plus the LittleFS `data` folder.
2. Bench-test physical Start/Stop/Reset and web Start/End/Reset.
3. Test both lanes and the complete light sequence.
4. Deliberately test clean, late, mixed, and early exchanges around the 3-second sensor lockout.
5. Confirm saved races, dog names/lineups, faults, and Settings persistence.
6. Test at the training/event location to compare physical-input latency and tablet/Wi-Fi responsiveness.

1.6.3 has had static source checks, but it has **not yet been compiled or hardware-tested** in this repository workflow.

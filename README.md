# Flyball Timing System

ESP32-based flyball timing and light-tree controller.

## Current development version

**1.6.3** is based on the prior 1.6.2 source and contains the first cleanup pass for returning the system to active development.

### 1.6.3 changes

- Fixed the queued start-light regression introduced in 1.6.2. A queued `START_SEQUENCE` can now begin after `timing_start()` has transitioned the race from `IDLE` to `COUNTDOWN`.
- Corrected the firmware version reported by settings/API from the stale `1.5.5` value to `1.6.3`.
- Retains the 1.6.2 split-core architecture: timing/buttons/sensors/lights on Core 1; HTTP/WebSocket/OTA on Core 0.
- Retains removal of high-frequency raw button Serial logging found in earlier builds.
- Reduced idle/ended LED load: the 200-pixel WS2812 chain is now refreshed only when alignment, fault, winner, or race state changes instead of on every ~1 ms timing tick.
- WebSocket sends now stay on Core 0; Core 1 only requests a UI push, reducing cross-core networking contention.
- FastLED power/brightness configuration is cached instead of being reapplied every timing tick.
- Normalized header filename capitalization for case-sensitive builds.
- Added a sunlight-friendly Light Mode toggle to the web UI; the choice is remembered per browser/tablet.
- Removed the decorative background image so both themes use solid backgrounds for better outdoor readability and less web/flash overhead.

## Branch policy

- `main`: legacy code until 1.6.3 is hardware-tested.
- `legacy-v1.3.5`: preserved copy of the original GitHub state.
- `develop-v1.6.3`: current test candidate.

Do not promote 1.6.3 to `main` until physical start/stop/reset, both lanes, light sequence, UI control, and race saving have been bench-tested.

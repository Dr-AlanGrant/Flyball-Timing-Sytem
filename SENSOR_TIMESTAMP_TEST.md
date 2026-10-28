# LEFT lane wireless timestamp test (experimental)

Branch: **test/wifi-sensor-timestamp-compare**
Repository: **Dr-AlanGrant/Flyball-Timing-Sytem** (the repo really is spelled "Sytem").

## Scope and safety

The existing flyball tree firmware still makes all race and fault decisions from the original **hardwired** inputs. The new code only adds passive input interrupts, WiFi synchronization, event comparisons, and a RAM-based CSV log. Neither the original light sequence nor race result logic has been changed.

The new node records LEFT START and LEFT PASS; the master records wired START/PASS events for BOTH lanes. Only left events can have wireless comparisons. Raw edge timestamps are recorded even when the official 2.5-second race lockout would ignore that event.

## New 10 ms stable-input filter

The official tree timing inputs now require START/PASS to remain continuously active for **10 ms** before the event is accepted. The accepted event still uses the timestamp from the **first raw edge**, so the validation window does not add 10 ms to the measured dog time. A beam that returns clear before 10 ms is counted as a rejected glitch and cannot create an early-pass/false-start event.

The side WiFi sensor node applies the same 10 ms validation before transmitting an event, again preserving its first-edge timestamp. Its Serial Monitor reports START/PASS raw, accepted, and rejected-glitch counters. The tree's `/sensor-test` page reports equivalent filter counters for all four wired inputs.

**Do not use as a competition timing replacement.** This is a diagnostic branch and has not been compiled with an ESP32 toolchain or tested on the hardware.

## Master ESP32 existing wiring (unchanged)

| Beam | Master GPIO |
| --- | --- |
| LEFT START | GPIO21 |
| LEFT PASS (EARLY in code) | GPIO22 |
| RIGHT START | GPIO17 |
| RIGHT PASS (EARLY in code) | GPIO5 |

These come directly from Config.h. Its SENSOR_ACTIVE_HIGH=1 setting means the master considers HIGH to be the active level. It does **not** identify the voltage, wiring type, output drive capability or insulation of your sensor.

## New sensor ESP32 pinout

| New ESP32 pin | Connection |
| --- | --- |
| GPIO32 | LEFT START optocoupler collector/output |
| GPIO33 | LEFT PASS optocoupler collector/output |
| GND | Both optocoupler transistor-side emitters/output-ground terminals |
| USB or appropriate 5V/VIN | Regulated supply, only within the specific dev board's rating |

Each GPIO uses INPUT_PULLUP and triggers on FALLING when its optocoupler output conducts. The sensor-side wires remain connected exactly as before. **Do not put any signal over 3.3V onto the new ESP32 GPIO.** Do not feed raw 12V/24V into the ESP32 power pin.

### Bare PC817-type optocoupler example — sourcing, active-HIGH sensor output ONLY

For each channel, separately:

- Sensor active-HIGH output -> current limiting resistor -> PC817 pin 1 (LED anode)
- PC817 pin 2 (LED cathode) -> sensor-side ground
- PC817 pin 4 (collector) -> new ESP32 GPIO32 for START, GPIO33 for PASS
- PC817 pin 3 (emitter) -> new ESP32 GND

Choose the resistor based on the **measured active sensor output voltage**, assuming approximately 1.2V LED forward drop and a few mA LED current:

| Measured active HIGH level | Starting resistor per bare opto |
| --- | --- |
| 3.3V | 470 ohm |
| 5V | 1k ohm |
| 12V | 3.3k ohm |
| 24V | 6.8k ohm, at least 1/4W |

If your optocoupler is a **module**, check its built-in resistor and rated input voltage instead. If the sensor is **active LOW / NPN open collector**, the input-side wiring must change — do not follow the example blindly. Confirm the actual signal voltage, wiring and sensor output current capability before connecting. Check that adding optocoupler LED current does not change the existing wired signal, especially if it uses a weak pull-up. Keep transistor-to-node connections short. Sensor-side ground and ESP32-side ground do not need to be directly bridged through the optocoupler.

## Arduino IDE — master and node are separate sketches

### Main tree

Download this **test branch**, not main. Master sketch: Flyballtimer1_6_5.ino, along with ALL root-level .cpp and .h files, including new SensorTest.cpp, SensorTest.h, SensorTestProtocol.h. Preserve partitions.csv and the data directory. If Arduino IDE asks to move the sketch into a folder named Flyballtimer1_6_5, move all the main source files and partitions.csv into that folder too. Do not add the sensor-esp32 folder to the main sketch.

Compile/flash the master as you do the current tree, using the same ESP32 board package and supporting libraries. The current LittleFS web assets were not altered, so an existing flashed UI should continue to work. Bench-test buttons, hardwired sensors, light sequence, fault behavior, prior races and the UI.

### Sensor node

Open sensor-esp32/SensorNode/SensorNode.ino as a completely separate Arduino sketch. At the top, edit WIFI_SSID and WIFI_PASSWORD to match the AP name/password **actually saved in the tree's Settings**. Repository defaults are FlyballAP1 / flyball1, but these may be customized. Flash to the *new* ESP32, not the tree. Use a normal classic ESP32 dev-board pinout supporting GPIO32 and GPIO33. Serial Monitor speed: 115200 baud.

The node uses the tree AP gateway IP and UDP port 39321. The tree replies to the node's UDP port 39322. No Internet access is required.

## Clock behavior

- In IDLE or ENDED, the node requests sync approximately every 200ms. Four monotonic ESP32 timer values are used to estimate master-minus-node offset; low round-trip-time measurements are preferred.
- At the COUNTDOWN state the tree sends ACTIVE. The node **freezes** the offset and stops sending periodic sync requests. It continues sending sensor event packets. Once the race ends, READY resumes sync.
- Each event packet includes the raw node ISR timestamp, corrected timestamp (raw + stored offset), the correction amount, best sync round-trip time, age of the sync and sequence number.
- There is deliberately NO drift compensation in this first test build. We can plot timestamp differences through a race to decide whether it is needed.
- A UDP-derived offset can be wrong due to asymmetric network/processing delay. An ISR timestamp may also be delayed by LED timing or other interrupt handling. Do not assume sub-millisecond precision from timer resolution.

## CSV log

Connect a browser to the tree AP. Open **http://192.168.4.1/sensor-test** if your AP uses the default gateway IP (otherwise use the tree's actual AP IP). It displays a live summary and a CSV download link.

Additional endpoints:

- /v1/sensor-test — JSON summary
- /v1/sensor-test.csv — full retained event CSV; only available outside a race

The CSV contains: row, run, lane, sensor, status, wired_us, sensor_raw_us, sensor_corrected_us, wifi_received_us, offset_us, sync_rtt_us, sync_age_ms, error_us, delivery_lag_us, event_seq.

The `/sensor-test` status JSON also includes `stableFilterMs` plus raw/accepted/glitch/holdoff counters for LEFT START, LEFT PASS, RIGHT START, and RIGHT PASS. These counters survive race resets and clear on reboot.

The three statuses are MATCHED, WIRED_ONLY, and WIRELESS_ONLY. For a MATCHED row, error_us = corrected wireless sensor time - wired trigger time. Delivery lag = packet received time - wired trigger time. When no sync estimate exists, corrected time is 0 and error_us must NOT be interpreted as zero timing error. The run number identifies the tree's race start session; idle events may have the preceding run number.

**Storage limit: newest 640 records in RAM.** Older records roll off, and a power cycle erases the log. Export periodically. There is no flash logging or cloud upload for these measurements. Download is blocked during active races to avoid causing timing disturbances.

## First bench test

1. With everything unpowered, identify both actual sensor outputs. Measure inactive/active voltages and determine NPN/PNP, push-pull or open collector behavior before selecting optocoupler input wiring.
2. Flash master test firmware with node disconnected. Confirm original wired timing and controls are still correct.
3. Connect the sensor ESP32 with both optocouplers. Trigger START and PASS repeatedly in the READY state. Verify node Serial Monitor reports sync and main /sensor-test reports LEFT MATCHED rows. Briefly flick each input for less than 10 ms if you can do so safely; the glitch counter should increase without creating an accepted timing event. Compare with the original wire signal under load.
4. Allow 20–30 seconds of READY sync, then arm a race, trigger realistic pass/start events, and finish. Do not unplug or reset until exporting the CSV.
5. Repeat across multiple races, look for unmatched events, errors, high WiFi delivery lags, and error drift versus time within each race.
6. Test near the actual tree and with normal tablet/WiFi use. A good bench result alone is not a reliability proof.

### Important limits

Log rows reflect raw sensor activation edges, not necessarily official accepted race hits; the original firmware uses a 2.5-second blind window and configurable debounce. LEFT only has the wireless trial. Matching uses a 250ms window, so a badly unsynchronized packet may remain unmatched. Sensor node logs are not permanent. The software has not yet undergone physical or toolchain validation.

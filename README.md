# Flyball light tree 1.7.0-rc1

Bench-test candidate for the classic ESP32 with the existing custom 4 MB partition table. No changes to the tablet files, settings format, race storage layout, pinout, or wireless node firmware.

## Install and rollback

1. Record the version in the tree's Update screen and keep the matching previous firmware locally. The source for 1.6.6-test3 is commit 475f08df4d7d7ca54437aed805ba7f73d9dadc5f. The 1.6.6-test4-sensor baseline is 5090053bc995b3a4666c87e41b0bb89c405e178b on rollback/pre-1.7-sensor-5090053. A matching version label alone cannot identify uncommitted customizations.
2. Use only on the classic ESP32 with the existing 1.5 MiB OTA slots. If unsure, check the last build and partition file before flashing. Keep reliable power and a USB data cable handy.
3. With the tree idle, select the application .bin in Firmware and choose Upload Firmware. Leave the UI and filesystem alone. Confirm the reported version after reboot.
4. To revert, repeat step 3 with the matching old application. If networking fails, connect over USB, use the matching old sketch and partitions.csv in Flyballtimer1_6_5, select the original board and port in Arduino IDE, disable full flash erase and upload the sketch only. Do not format LittleFS. No automatic rollback is promised.

## What's changed

- Both edges of each wired beam now enter a separate scoring queue from the GPIO interrupt. Wi-Fi timestamps remain comparison-only. A 10 ms continuous break is required. The original interrupt time determines order, with PASS winning exact timestamp ties.
- The 2.5 second lockout starts on each accepted START. A break begun during lockout must clear and break again. The settings still control repeat suppression. Green uses the return of FastLED.show(). This software reference needs optical verification. Clock units of microseconds do not imply microsecond accuracy.
- Visit /sensor-test after End and download /v1/timing.csv before starting another race or turning off power. The newest 192 records remain in RAM through reset. Relative time is in microseconds from green (countdown if no green). Decisions carry the first edge time, so sort by boot_us for chronology.
- A scoring queue overflow invalidates the run. Both fault indicators stay red after End and the result is neither saved nor queued for upload. Check scoringQueueDrops on /sensor-test. A wiredQueueDrops count alone concerns the separate Wi-Fi comparison log. Discard any invalid run, inspect wiring and reset.

## Bench checklist

Use a test event or disable uploads. Verify both buttons and web controls, front and rear lamps, alignment, dog names, four-dog and rerun sequences, saved results and fault colors on the tablet. Compare CSV with a known pulse source for 9 ms and 11 ms pulses, 2499 ms and 2501 ms lockout boundaries and both exchange orders at 1–10 ms separation. Repeat with Wi-Fi busy and disconnected. Check green against a photodiode or high-speed video. Timing accuracy, event loss under physical noise and race-day reliability remain unverified.

## Rebuild

Run sh tests/run.sh with g++ on Linux. This exercises Timing.cpp with stubbed hardware and storage. It does not test interrupt delivery, LEDs, network, flash or real-time scheduling.

The candidate was compiled with Arduino ESP32 3.3.5, FastLED 3.9.15, WebSockets 2.7.1 and ArduinoJson 7.4.2. Put root sketch files including partitions.csv in Flyballtimer1_6_5 and use ESP32 Dev Module. The build used esp32:esp32:esp32:PartitionScheme=min_spiffs with the sketch's custom partitions.csv overriding the preset. Always check the actual binary against 1,572,864 bytes even if Arduino reports a larger limit. The application is 1,378,560 bytes. Do not upload a merged, partition or bootloader binary in Firmware.

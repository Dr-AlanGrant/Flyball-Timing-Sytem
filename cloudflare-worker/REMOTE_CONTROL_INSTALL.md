# Remote control test install

This adds simple outbound remote control to the existing Flyball Timing System.

## What the ESP32 does

- POSTs live state to `/api/device/poll` approximately every 2 seconds when online.
- Backs off to approximately 10 seconds after a failed poll.
- Receives at most one command in response headers.
- Supported commands: `start`, `end`, `reset`.
- Timing, sensors, countdown, faults, lights, and final race calculations remain local.
- The last processed command ID is persisted so a reboot cannot re-run an old command.
- Final result uploads continue through the existing `/api/data` queue.

## Cloudflare steps

1. Open the D1 database already bound to the timing Worker.
2. Open its Console and run all of `REMOTE_CONTROL_SCHEMA.sql`.
3. Open Workers & Pages -> the existing flyball timing Worker -> Edit Code.
4. Find:
   `var app = new Hono2();`
5. Paste all of `REMOTE_CONTROL_PATCH.js` immediately below that line.
6. Deploy.
7. Open:
   `https://<your-worker-host>/control`
8. Enter the SAME API key already configured on the light tree and click Save Key.
9. Flash/OTA firmware 1.6.6-test1 or newer to the tree.

## Expected first test

With the tree online, /control should show ONLINE within a few seconds and display:
- IDLE/COUNTDOWN/GREEN/RUNNING/ENDED
- left/right ready state
- lane start/total values when available
- fault presence
- Wi-Fi SSID/RSSI
- pending final uploads
- firmware version

START, END, and RESET are still validated by the ESP32. A cloud command cannot bypass local race-state/readiness checks.

## Existing Worker assumptions

The patch matches the current Worker layout used by this repo:
- Hono app variable: `app`
- D1 binding: `DB`
- API secret: `API_KEY`

If the production Worker has renamed either binding, change only `c.env.DB` or `c.env.API_KEY` in the patch to match.

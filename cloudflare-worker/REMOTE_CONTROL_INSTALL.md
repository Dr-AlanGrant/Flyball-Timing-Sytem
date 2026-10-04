# Push remote control install

This upgrades the Flyball Timing System cloud control from 2-second command polling to a persistent outbound WebSocket.

## What changes

- The tree keeps one outbound secure WebSocket open to Cloudflare.
- START / END / RESET are pushed to the tree immediately.
- The tree still validates every command locally.
- The existing `/api/device/poll` route stays in place as an automatic fallback.
- Live state is pushed over the socket:
  - lane ready state
  - start time
  - dog times
  - per-dog faults
  - total
  - Wi-Fi/RSSI
  - pending uploads
  - firmware version
- `/control` receives live state through a browser WebSocket.
- `/control` includes a **Previous Races** link to `/dashboard`.
- Final race results still use the existing persistent `/api/data` queue.

## Required Cloudflare bindings

Existing bindings:

- D1: `TimingData` -> existing timing database
- secret: `API_KEY`

New binding:

- Durable Object: `TREE_HUB` -> exported class `TreeCommandHub`

The Durable Object is used only to hold the live WebSocket connections and relay messages. D1 remains the persistent state/history store.

## Cloudflare code update

1. Open the production timing Worker.
2. Open **Edit Code**.
3. Find:

   `var app = new Hono2();`

4. Replace the existing remote-control patch with the current contents of:

   `cloudflare-worker/REMOTE_CONTROL_PATCH.js`

5. Save the code as the new/latest Worker version.

The patch exports the Durable Object class:

`TreeCommandHub`

and adds:

- `GET /api/device/socket` - authenticated tree WebSocket
- `GET /api/device/watch` - read-only browser live-state WebSocket
- `POST /api/device/command` - stores command and immediately pushes it when the tree socket is online
- `GET /api/device/command/status` - command acknowledgement/result
- existing `POST /api/device/poll` - fallback delivery
- existing `GET /api/device/live`
- `GET /control`

## Provision TREE_HUB

Cloudflare requires a Durable Object namespace/class binding before the push route can work.

The binding name used by the code is exactly:

`TREE_HUB`

The class name is exactly:

`TreeCommandHub`

If Cloudflare's dashboard lets you add/select the Durable Object namespace directly:

1. Worker -> **Settings** -> **Bindings**
2. Add **Durable Object**
3. Variable/binding name: `TREE_HUB`
4. Select the namespace backed by `TreeCommandHub`
5. Deploy the binding change.

If the namespace has not been provisioned yet, provision the exported class with Wrangler once, then the dashboard binding can point to it. Current Cloudflare configuration is:

```json
{
  "durable_objects": {
    "bindings": [
      {
        "name": "TREE_HUB",
        "class_name": "TreeCommandHub"
      }
    ]
  },
  "exports": {
    "TreeCommandHub": {
      "type": "durable-object",
      "storage": "sqlite"
    }
  }
}
```

No application data is stored in the Durable Object; SQLite storage is only the required backing type for a new Durable Object class.

## Deployment order

Use this order so control never becomes unavailable:

1. Deploy the updated Worker code and `TREE_HUB` binding.
2. Confirm the existing `/control` and `/api/device/live` pages still load.
3. OTA firmware **1.6.6-test3** to the tree.
4. Open `/control`.
5. The page should show **LIVE PUSH**.
6. The tree's local `/v1/api/status` should show:
   - `"remoteTransport":"websocket"`
   - `"socketConnected":true`
   - `"remote":"socket online"`

If the Durable Object/socket is unavailable, the tree automatically falls back to the existing D1/HTTPS poll path.

## Expected control behavior

When START is pressed:

```text
browser -> Worker command endpoint -> TREE_HUB -> existing tree WebSocket -> ESP32
```

There is no 0-2 second polling wait in the normal path.

The control page waits for the tree acknowledgement and displays the actual local result, including:

- accepted
- rejected - lanes not ready
- rejected - race not IDLE
- rejected - END 5-second lockout
- rejected - race not ENDED

## Firmware

Firmware **1.6.6-test3** adds:

- persistent outbound WSS control connection
- automatic reconnect
- HTTPS poll fallback
- live start/dog-time/fault payloads
- fast live-state pushes while a race is active
- normal 2-second state heartbeat while idle/ended
- the TLS/network recovery and diagnostics added in 1.6.6-test2

Timing, sensor input processing, fault detection, light sequencing, and final race calculation remain local and unchanged.

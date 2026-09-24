#include "WebApi.h"
#include "Lights.h"
#include "Settings.h"
#include "Timing.h"
#include "ApiUpload.h"

#include <ESPmDNS.h>
#include <WiFi.h>          // ESP32
#include <WebServer.h>     // ESP32 HTTP server
#include <WebSocketsServer.h>
#include <LittleFS.h>
#include <ArduinoJson.h>

WebServer server(80);
WebSocketsServer ws(81);

static bool wsAnyClients = false;
static volatile bool wsPushRequested = false;
static unsigned long lastPushMs = 0;
static const unsigned long PUSH_INTERVAL_MS = 250;   // WS broadcast cadence
static const unsigned long END_LOCKOUT_MS = 5000;


// ---- fwd decls for handlers/helpers ----
static void handle_selftest();
static bool wifi_connect_from_list(uint32_t perAttemptMs = 8000);
static bool wifi_apply_from_settings();   // <== needed by /v1/wifi/apply

// NEW: dogs/lineup + links helpers/handlers
static bool readJsonFile(const char* path, DynamicJsonDocument& doc);
static bool writeJsonFile(const char* path, const DynamicJsonDocument& doc);
static void handle_links();   // /v1/links

// ---- helpers ----
static inline void addNoCacheHeaders() {
  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  server.sendHeader("Pragma", "no-cache");
  server.sendHeader("Expires", "0");
}
static inline void addCORS() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET,POST,OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
}

// =================== Live JSON ===================
static void build_live_json(JsonDocument& doc) {
  doc["version"]    = settings.version;
  doc["deviceId"]   = settings.deviceId;
  doc["deviceName"] = settings.deviceName;
  doc["state"]      = (int)race.state;   // 0=IDLE,1=COUNTDOWN,2=GREEN,3=RUNNING,4=ENDED
  doc["startedAt"]  = race.startedAt;
  doc["greenAt"]    = race.greenAt;
  doc["nowMs"]      = (uint32_t)millis();

  const bool leftAligned  = lights_is_lane_aligned_left();
  const bool rightAligned = lights_is_lane_aligned_right();

  doc["leftAligned"]  = leftAligned;
  doc["rightAligned"] = rightAligned;

  doc["winner"] = (int)race.winner;

  // UI button guards
  bool canStart = (race.state == RS_IDLE);
  bool canEnd   = (race.state == RS_GREEN || race.state == RS_RUNNING);
  bool canIdle  = (race.state == RS_ENDED);   // expose "Idle" as Reset button

  // If you want Start to require alignment strictly, uncomment:
  // canStart = canStart && (leftAligned && (settings.singleLaneTest || rightAligned));

  doc["canStart"] = canStart;
  doc["canEnd"]   = canEnd;
  doc["canIdle"]  = canIdle;

  {
    auto& L = race.lanes[LEFT_LANE];
    auto left = doc.createNestedObject("left");
    left["name"]  = settings.laneLeftName;
    left["count"] = get_count(LEFT_LANE);
    left["start"] = get_start_time(LEFT_LANE);
    left["total"] = get_total_time(LEFT_LANE);

    auto times  = left.createNestedArray("times");
    auto faults = left.createNestedArray("faults");

    const uint8_t nTimes  = get_count(LEFT_LANE);
    const uint8_t nFaults = max(nTimes, L.nextDogToStart);

    for (uint8_t i = 0; i < nTimes;  ++i) times.add(get_time(LEFT_LANE, i));
    for (uint8_t i = 0; i < nFaults; ++i) faults.add(L.dogFaults[i]);
  }

  {
    auto& R = race.lanes[RIGHT_LANE];
    auto right = doc.createNestedObject("right");
    right["name"]  = settings.laneRightName;
    right["count"] = get_count(RIGHT_LANE);
    right["start"] = get_start_time(RIGHT_LANE);
    right["total"] = get_total_time(RIGHT_LANE);

    auto times  = right.createNestedArray("times");
    auto faults = right.createNestedArray("faults");

    const uint8_t nTimes  = get_count(RIGHT_LANE);
    const uint8_t nFaults = max(nTimes, R.nextDogToStart);

    for (uint8_t i = 0; i < nTimes;  ++i) times.add(get_time(RIGHT_LANE, i));
    for (uint8_t i = 0; i < nFaults; ++i) faults.add(R.dogFaults[i]);
  }

  {
    auto net = doc.createNestedObject("net");
    net["apSSID"] = settings.apSsid.length() ? settings.apSsid : DEF_AP_SSID;
    net["staSSID"]= (WiFi.status()==WL_CONNECTED) ? WiFi.SSID() : "";
    net["staIP"]  = (WiFi.status()==WL_CONNECTED) ? WiFi.localIP().toString() : "";
    net["rssi"]   = (WiFi.status()==WL_CONNECTED) ? (int)WiFi.RSSI() : 0;
  }
}

static String live_json(bool forceRebuild = false) {
  static uint32_t lastBuild = 0;
  static String cached;
  uint32_t now = millis();
  if (forceRebuild || now - lastBuild >= 100 || cached.length()==0) {
    StaticJsonDocument<900> doc;  // generous headroom
    build_live_json(doc);
    String out; out.reserve(800);
    serializeJson(doc, out);
    cached = out;
    lastBuild = now;
  }
  return cached;
}

// =================== Static file serving ===================
static const char* guess_mime(const String& path) {
  if (path.endsWith(".html")) return "text/html";
  if (path.endsWith(".htm"))  return "text/html";
  if (path.endsWith(".js"))   return "application/javascript";
  if (path.endsWith(".css"))  return "text/css";
  if (path.endsWith(".json")) return "application/json";
  if (path.endsWith(".png"))  return "image/png";
  if (path.endsWith(".jpg") || path.endsWith(".jpeg")) return "image/jpeg";
  if (path.endsWith(".svg"))  return "image/svg+xml";
  if (path.endsWith(".ico"))  return "image/x-icon";
  if (path.endsWith(".woff")) return "font/woff";
  if (path.endsWith(".woff2"))return "font/woff2";
  return "application/octet-stream";
}

static bool serve_any_file(const String& uri) {
  if (!LittleFS.begin()) return false;
  String path = uri;
  if (path == "/") path = "/index.html";
  if (!LittleFS.exists(path)) return false;
  File f = LittleFS.open(path, "r");
  if (!f) return false;
  server.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");
  server.streamFile(f, guess_mime(path));
  f.close();
  return true;
}

// =================== HTTP Handlers ===================
static void send_not_found() { server.send(404, "text/plain", "Not found"); }

static void handle_root() {
  if (!serve_any_file("/index.html")) {
    addNoCacheHeaders(); addCORS();
    server.send(200, "text/plain", "UI missing. Upload /data files to LittleFS.");
  }
}

static void handle_fslist() {
  addNoCacheHeaders(); addCORS();

  StaticJsonDocument<4096> d;
  JsonArray arr = d.createNestedArray("files");
  size_t totalSize = 0;

  if (LittleFS.begin()) {
    File root = LittleFS.open("/");
    if (root) {
      File f = root.openNextFile();
      while (f) {
        JsonObject o = arr.createNestedObject();
        o["name"] = f.name();
        o["size"] = (uint32_t)f.size();
        totalSize += (size_t)f.size();
        f = root.openNextFile();
      }
    }
  }

  d["total"] = (uint32_t)totalSize;
  d["count"] = (uint32_t)arr.size();

  String out; serializeJson(d, out);
  server.send(200, "application/json", out);
}

static void handle_file(const String& path, const char* mime) {
  if (!LittleFS.begin() || !LittleFS.exists(path)) { server.send(404, "text/plain", "Not found"); return; }
  File f = LittleFS.open(path, "r");
  server.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");
  server.streamFile(f, mime);
  f.close();
}

static void handle_settings_get() { addNoCacheHeaders(); addCORS(); server.send(200,"application/json", settings_as_json()); }

static void handle_settings_post() {
  addNoCacheHeaders(); addCORS();
  if (server.method() == HTTP_OPTIONS) { server.send(204); return; }
  String body;
  if (server.hasArg("plain")) body = server.arg("plain");

  if (settings_from_json(body)) {
    settings_save();         // persist to /settings.json
    ws_broadcast_live();     // push updated live JSON (so UI shows it instantly)
    server.send(200, "application/json", "{\"ok\":true}");
  } else {
    server.send(400, "application/json", "{\"ok\":false}");
  }
}

// -----------Wifi Scanner----------
static void handle_wifi_scan() {
  addNoCacheHeaders(); addCORS();
  if (server.method() == HTTP_OPTIONS) { server.send(204); return; }

  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_FAILED || n == -2) {
    // no scan in progress; kick one off (blocking for simplicity)
    WiFi.scanDelete();
    n = WiFi.scanNetworks(/*async=*/false, /*hidden=*/true);
  }
  StaticJsonDocument<2048> d;
  JsonArray arr = d.to<JsonArray>();
  for (int i = 0; i < n; ++i) {
    JsonObject o = arr.createNestedObject();
    o["ssid"]   = WiFi.SSID(i);
    o["rssi"]   = WiFi.RSSI(i);
    o["chan"]   = WiFi.channel(i);
    o["secure"] = (WiFi.encryptionType(i) != WIFI_AUTH_OPEN);
  }
  WiFi.scanDelete();
  String out; serializeJson(d, out);
  server.send(200, "application/json", out);
}

// ---- Button handlers (state-safe) ----
// ---- Button handlers (state-safe) ----
static void handle_start() {
  addNoCacheHeaders(); addCORS();
  if (server.method() == HTTP_OPTIONS) { server.send(204); return; }

  Serial.printf("[WebApi] /v1/start called, race.state=%d\n", race.state);

  if (race.state != RS_IDLE) {
    server.send(409, "application/json", "{\"ok\":false,\"msg\":\"not idle\"}");
    return;
  }

  // Optional: enforce lane alignment like the button code does
  if (!lights_is_fully_aligned()) {
    server.send(409, "application/json", "{\"ok\":false,\"msg\":\"lanes not aligned\"}");
    return;
  }

  // IMPORTANT: with the queued Lights API this is safe AND matches your button logic:
  // 1) lights start sequence (enqueue to Core 1)
  // 2) timing_start (stamps startedAt / transitions timing state)
  lights_start_sequence();   // enqueues; Core 1 will render deterministically
  timing_start();            // updates timing immediately

  ws_broadcast_live();
  server.send(200, "application/json", "{\"ok\":true}");
}

static void handle_end() {
  addNoCacheHeaders(); addCORS();
  if (server.method() == HTTP_OPTIONS) { server.send(204); return; }

  Serial.printf("[WebApi] /v1/end called, race.state=%d\n", race.state);

  // Friendly pre-checks for UX feedback
  if (race.startedAt == 0) {
    server.send(409, "application/json", "{\"ok\":false,\"msg\":\"never started\"}");
    return;
  }
  if (millis() - race.startedAt < END_LOCKOUT_MS) {
    server.send(409, "application/json", "{\"ok\":false,\"msg\":\"end locked out for 5s after start\"}");
    return;
  }

  // timing_end sets RS_ENDED and saves; lights will show ENDED on next tick
  timing_end();
  ws_broadcast_live();
  server.send(200, "application/json", "{\"ok\":true}");
}

static void handle_reset() {
  addNoCacheHeaders(); addCORS();
  if (server.method() == HTTP_OPTIONS) { server.send(204); return; }

  Serial.printf("[WebApi] /v1/reset called, race.state=%d\n", race.state);

  if (race.state != RS_ENDED) {
    server.send(409, "application/json", "{\"ok\":false,\"msg\":\"not ended\"}");
    return;
  }

  // Reset timing first; then ask lights to render IDLE (queued to Core 1)
  timing_reset_current();    // back to RS_IDLE, clears winner in timing logic as needed
  lights_stop();             // queues idle/ended frame selection to Core 1

  ws_broadcast_live();
  server.send(200, "application/json", "{\"ok\":true}");
}

// ---- Live data & debug ----
static void handle_data()  { addNoCacheHeaders(); addCORS(); server.send(200,"application/json", live_json()); }
static void handle_api_status() { addNoCacheHeaders(); addCORS(); server.send(200,"application/json", apiupload_status_json()); }
static void handle_api_pending() { addNoCacheHeaders(); addCORS(); server.send(200,"application/json", apiupload_pending_json()); }
static void handle_api_ack() {
  addNoCacheHeaders(); addCORS();
  if (server.method() == HTTP_OPTIONS) { server.send(204); return; }
  if (!server.hasArg("plain")) { server.send(400, "application/json", "{\"ok\":false,\"error\":\"missing body\"}"); return; }

  StaticJsonDocument<128> d;
  DeserializationError e = deserializeJson(d, server.arg("plain"));
  if (e || !d.containsKey("run")) { server.send(400, "application/json", "{\"ok\":false,\"error\":\"run required\"}"); return; }

  const uint32_t run = d["run"].as<uint32_t>();
  const bool ok = apiupload_ack(run);
  server.send(ok ? 200 : 404, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false}");
}

static void handle_debug_pins() {
  StaticJsonDocument<256> d;
  d["Ls"]  = digitalRead(START_LEFT_PIN);
  d["Lr"]  = digitalRead(EARLY_LEFT_PIN);
  d["Rs"]  = digitalRead(START_RIGHT_PIN);
  d["Rr"]  = digitalRead(EARLY_RIGHT_PIN);
  d["BtnS"] = digitalRead(BTN_START_STOP_PIN);
  d["BtnR"] = digitalRead(BTN_RESET_PIN);
  d["state"] = (int)race.state;
  d["Lnext"] = race.lanes[LEFT_LANE].nextDogToStart;
  d["Rnext"] = race.lanes[RIGHT_LANE].nextDogToStart;
  d["Lfin"]  = race.lanes[LEFT_LANE].finishedCount;
  d["Rfin"]  = race.lanes[RIGHT_LANE].finishedCount;
  String out; serializeJson(d,out);
  addNoCacheHeaders(); addCORS();
  server.send(200,"application/json", out);
}

// ---- NEW: self-test endpoint ----
static void handle_selftest() {
  StaticJsonDocument<256> d;
  d["state"]   = (int)race.state;   // 0=IDLE,1=COUNTDOWN,2=GREEN,3=RUNNING,4=ENDED
  d["running"] = lights.running;
  d["phase"]   = lights.phase;      // sequence phase
  d["greenAt"] = lights.greenAt;
  d["singleLaneTest"] = settings.singleLaneTest;
  d["leftAligned"]  = lights_is_lane_aligned_left();
  d["rightAligned"] = lights_is_lane_aligned_right();
  addNoCacheHeaders(); addCORS();
  String out; serializeJson(d, out);
  server.send(200, "application/json", out);
}

// ---- NEW: dogs/lineup persistence ----
static bool readJsonFile(const char* path, DynamicJsonDocument& doc) {
  if (!LittleFS.begin()) return false;
  File f = LittleFS.open(path, "r");
  if (!f) return false;
  DeserializationError e = deserializeJson(doc, f);
  f.close();
  return !e;
}
static bool writeJsonFile(const char* path, const DynamicJsonDocument& doc) {
  if (!LittleFS.begin()) return false;
  File f = LittleFS.open(path, "w");
  if (!f) return false;
  if (serializeJson(doc, f) == 0) { f.close(); return false; }
  f.close(); return true;
}

// /v1/dogs  GET -> {dogs:[...]}   POST -> {dogs:[...]}
void api_get_dogs() {
  addNoCacheHeaders(); addCORS();
  DynamicJsonDocument doc(4096);
  if (!readJsonFile("/dogs.json", doc)) {
    // ensure shape if file missing
    doc.clear(); JsonArray arr = doc.createNestedArray("dogs"); (void)arr;
  }
  String out; serializeJson(doc, out);
  server.send(200, "application/json", out);
}
void api_post_dogs() {
  addNoCacheHeaders(); addCORS();
  if (server.method() == HTTP_OPTIONS) { server.send(204); return; }
  if (!server.hasArg("plain")) { server.send(400, "text/plain", "No body"); return; }

  DynamicJsonDocument in(4096);
  DeserializationError e = deserializeJson(in, server.arg("plain"));
  if (e) { server.send(400, "text/plain", "Bad JSON"); return; }

  DynamicJsonDocument out(4096);
  JsonArray arr = out.createNestedArray("dogs");
  if (in["dogs"].is<JsonArray>()) {
    for (JsonVariant v : in["dogs"].as<JsonArray>()) {
      const char* s = v.as<const char*>();
      if (s && *s) arr.add(s);
    }
  }
  if (!writeJsonFile("/dogs.json", out)) { server.send(500, "text/plain", "Save failed"); return; }
  server.send(200, "application/json", "{\"ok\":true}");
}

// /v1/lineup  GET ?seq=123 -> lineup | {}     POST body -> upsert lineup by seqStart
void api_get_lineup() {
  addNoCacheHeaders(); addCORS();
  if (!server.hasArg("seq")) { server.send(400, "text/plain", "Missing seq"); return; }
  const String key = server.arg("seq");

  DynamicJsonDocument all(16384);
  (void)readJsonFile("/lineups.json", all);

  DynamicJsonDocument out(1024);
  JsonVariant v = all[key];
  if (!v.isNull()) out.set(v);

  String s; serializeJson(out, s);
  server.send(200, "application/json", s);
}
void api_post_lineup() {
  addNoCacheHeaders(); addCORS();
  if (server.method() == HTTP_OPTIONS) { server.send(204); return; }
  if (!server.hasArg("plain")) { server.send(400, "text/plain", "No body"); return; }

  DynamicJsonDocument in(4096);
  DeserializationError e = deserializeJson(in, server.arg("plain"));
  if (e) { server.send(400, "text/plain", "Bad JSON"); return; }

  if (!in.containsKey("seqStart")) { server.send(400, "text/plain", "Need seqStart"); return; }
  String key = String( in["seqStart"].as<unsigned long>() );

  DynamicJsonDocument all(16384);
  (void)readJsonFile("/lineups.json", all);

  JsonObject dst = all.createNestedObject(key);
  dst["leftTeam"]  = in["leftTeam"]  | "";
  dst["rightTeam"] = in["rightTeam"] | "";

  // copy arrays safely
  JsonArray L = dst.createNestedArray("leftDogs");
  if (in["leftDogs"].is<JsonArray>()) for (JsonVariant v : in["leftDogs"].as<JsonArray>()) { const char* s=v.as<const char*>(); if(s&&*s) L.add(s); }
  JsonArray R = dst.createNestedArray("rightDogs");
  if (in["rightDogs"].is<JsonArray>()) for (JsonVariant v : in["rightDogs"].as<JsonArray>()) { const char* s=v.as<const char*>(); if(s&&*s) R.add(s); }

  if (!writeJsonFile("/lineups.json", all)) { server.send(500, "text/plain", "Save failed"); return; }
  server.send(200, "application/json", "{\"ok\":true}");
}

// ---- NEW: quick-links for troubleshooting ----
static void handle_links() {
  addNoCacheHeaders(); addCORS();
  StaticJsonDocument<2048> d;
  JsonArray a = d.createNestedArray("links");
  // core live + races
  a.add("/v1/data");
  a.add("/v1/races?limit=10");
  a.add("/v1/races?index=0");
  // wifi + settings
  a.add("/v1/wifi");
  a.add("/v1/wifi/scan");
  a.add("/v1/wifi/apply");
  a.add("/v1/settings");
  a.add("/v1/api/status");
  a.add("/v1/api/pending");
  // debug
  a.add("/v1/selftest");
  a.add("/v1/debug/pins");
  a.add("/v1/fs");
  // dogs + lineup
  a.add("/v1/dogs");
  a.add("/v1/lineup?seq=<startedAt>");
  String out; serializeJson(d, out);
  server.send(200, "application/json", out);
}

// =================== Wi-Fi / mDNS ===================
// Try to connect to any saved Wi-Fi network (two passes)
static bool wifi_connect_from_list(uint32_t perAttemptMs) {
  if (settings.wifiCount == 0) return false;

  for (int pass=0; pass<2; ++pass) {
    for (uint8_t i=0;i<settings.wifiCount;i++) {
      const String& ssid = settings.wifi[i].ssid;
      const String& pass = settings.wifi[i].pass;
      if (!ssid.length()) continue;

      Serial.printf("[WiFi] Trying %s (pass %d)\n", ssid.c_str(), pass+1);
      WiFi.begin(ssid.c_str(), pass.c_str());

      unsigned long start = millis();
      while (millis() - start < perAttemptMs) {
        wl_status_t st = WiFi.status();
        if (st == WL_CONNECTED) {
          Serial.printf("[WiFi] STA connected: %s  IP=%s  RSSI=%d\n",
                        WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), (int)WiFi.RSSI());
          return true;
        }
        delay(100);
      }
      Serial.printf("[WiFi] Timeout on %s\n", ssid.c_str());
    }
  }
  return false;
}

// Apply current Settings.wifi[] list or legacy uplink to connect STA
static bool wifi_apply_from_settings() {
  // First try the new wifi[] list
  if (wifi_connect_from_list(8000)) return true;

  // Fallback to legacy single uplink (backwards compatibility)
  if (settings.uplink.ssid.length()) {
    Serial.printf("[WiFi] (legacy) Trying uplink '%s' ...\n", settings.uplink.ssid.c_str());
    WiFi.begin(settings.uplink.ssid.c_str(), settings.uplink.pass.c_str());

    unsigned long start = millis();
    while (millis() - start < 8000) {
      if (WiFi.status() == WL_CONNECTED) {
        Serial.printf("[WiFi] STA connected: %s  IP=%s  RSSI=%d\n",
                      WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), (int)WiFi.RSSI());
        return true;
      }
      delay(100);
    }
    Serial.println("[WiFi] Legacy uplink timeout.");
  }
  return false;
}

void wifi_begin_ap_sta() {
  WiFi.mode(WIFI_MODE_APSTA);

  // Optional: keep AP on a predictable subnet
  // IPAddress apIP(192,168,4,1), gw(192,168,4,1), mask(255,255,255,0);
  // WiFi.softAPConfig(apIP, gw, mask);

  const String apName = settings.apSsid.length() ? settings.apSsid : String(DEF_AP_SSID);
  const String apPass = settings.apPass.length() ? settings.apPass : String(DEF_AP_PASS);

  if (apPass.length() < 8) {
    WiFi.softAP(apName.c_str());
    Serial.printf("[WiFi] AP started (OPEN): SSID='%s' IP=%s\n", apName.c_str(), WiFi.softAPIP().toString().c_str());
  } else {
    WiFi.softAP(apName.c_str(), apPass.c_str());
    String masked(apPass.length(), '*');
    Serial.printf("[WiFi] AP started: SSID='%s' PASS='%s' IP=%s\n", apName.c_str(), masked.c_str(), WiFi.softAPIP().toString().c_str());
  }

  // Try saved Wi-Fi list (also migrates old 'uplink' that was loaded into list by settings_begin)
  bool staUp = wifi_connect_from_list(8000);

  // mDNS on both AP and STA (same hostname)
  if (MDNS.begin("flyball")) {
    MDNS.addService("http", "tcp", 80);
    Serial.println("[mDNS] flyball.local ready");
  } else {
    Serial.println("[mDNS] start FAILED");
  }

  // Legacy single uplink (in case UI didn't migrate yet)
  if (!staUp && settings.uplink.ssid.length()) {
    Serial.printf("[WiFi] (legacy) Trying uplink '%s' ...\n", settings.uplink.ssid.c_str());
    WiFi.begin(settings.uplink.ssid.c_str(), settings.uplink.pass.c_str());
  }
}

// =================== Server bootstrap ===================
void webapi_begin() {
  LittleFS.begin();  // mount once at boot
  wifi_begin_ap_sta();

  // Explicit routes for common assets
  server.on("/",        handle_root);
  server.on("/index.html", [](){ handle_file("/index.html","text/html"); });
  server.on("/app.js",  [](){ handle_file("/app.js","application/javascript"); });
  server.on("/app.css", [](){ handle_file("/app.css","text/css"); });
  server.on("/favicon.ico", [](){ handle_file("/favicon.ico","image/x-icon"); });

  // Wi-Fi + settings endpoints
  server.on("/v1/settings", HTTP_OPTIONS, [](){ addCORS(); server.send(204); });
  server.on("/v1/settings", HTTP_GET,  handle_settings_get);
  server.on("/v1/settings", HTTP_POST, handle_settings_post);

  server.on("/v1/start", HTTP_OPTIONS, [](){ addCORS(); server.send(204); });
  server.on("/v1/start", HTTP_POST, handle_start);

  server.on("/v1/end", HTTP_OPTIONS, [](){ addCORS(); server.send(204); });
  server.on("/v1/end",  HTTP_POST, handle_end);

  // Treat /v1/reset as "Idle" re-arm button
  server.on("/v1/reset", HTTP_OPTIONS, [](){ addCORS(); server.send(204); });
  server.on("/v1/reset", HTTP_POST, handle_reset);

  server.on("/v1/data",  HTTP_GET, handle_data);
  server.on("/v1/api/status", HTTP_GET, handle_api_status);
  server.on("/v1/api/pending", HTTP_GET, handle_api_pending);
  server.on("/v1/api/ack", HTTP_OPTIONS, [](){ addCORS(); server.send(204); });
  server.on("/v1/api/ack", HTTP_POST, handle_api_ack);
  server.on("/v1/debug/pins", HTTP_GET, handle_debug_pins);
  server.on("/v1/selftest", HTTP_GET, handle_selftest);
  server.on("/v1/fs", HTTP_GET, handle_fslist);

  server.on("/v1/wifi/scan", HTTP_OPTIONS, [](){ addCORS(); server.send(204); });
  server.on("/v1/wifi/scan", HTTP_GET, handle_wifi_scan);

  // NEW: dogs/lineup + links
  server.on("/v1/dogs",   HTTP_OPTIONS, [](){ addCORS(); server.send(204); });
  server.on("/v1/dogs",   HTTP_GET,  api_get_dogs);
  server.on("/v1/dogs",   HTTP_POST, api_post_dogs);

  server.on("/v1/lineup", HTTP_OPTIONS, [](){ addCORS(); server.send(204); });
  server.on("/v1/lineup", HTTP_GET,  api_get_lineup);
  server.on("/v1/lineup", HTTP_POST, api_post_lineup);

  server.on("/v1/links", HTTP_GET, handle_links);

  // Apply/reconnect to saved Wi-Fi list now
  server.on("/v1/wifi/apply", HTTP_OPTIONS, [](){ addCORS(); server.send(204); });
  server.on("/v1/wifi/apply", HTTP_POST, [](){
    addNoCacheHeaders(); addCORS();
    bool ok = wifi_apply_from_settings();
    ws_broadcast_live();
    server.send(ok ? 200 : 503, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false}");
  });

  // ===== Wi-Fi list API =====
  // GET  /v1/wifi         -> { wifi: [ {ssid, pass}, ... ] }
  // POST /v1/wifi         -> body: { wifi: [ {ssid, pass}, ... ] }  (replaces list, saves, and tries reconnect)
  server.on("/v1/wifi", HTTP_GET, [](){
    addNoCacheHeaders(); addCORS();
    StaticJsonDocument<1024> d;
    JsonArray A = d.createNestedArray("wifi");
    for (uint8_t i=0;i<settings.wifiCount;i++) {
      JsonObject o = A.createNestedObject();
      o["ssid"] = settings.wifi[i].ssid;
      o["pass"] = settings.wifi[i].pass;
    }
    String out; serializeJson(d,out);
    server.send(200,"application/json", out);
  });

  server.on("/v1/wifi", HTTP_OPTIONS, [](){ addCORS(); server.send(204); });
  server.on("/v1/wifi", HTTP_POST, [](){
    addNoCacheHeaders(); addCORS();
    if (!server.hasArg("plain")) { server.send(400,"application/json","{\"ok\":false}"); return; }
    String body = server.arg("plain");
    if (!settings_from_json(body)) { server.send(400,"application/json","{\"ok\":false}"); return; }
    settings_save();

    // Try reconnect with new list
    WiFi.disconnect(true);
    delay(100);
    (void)wifi_apply_from_settings();

    ws_broadcast_live();
    server.send(200,"application/json","{\"ok\":true}");
  });

  // ===== Previous races API =====
  //   GET /v1/races?limit=N   -> array of summaries (newest first)
  //   GET /v1/races?index=i   -> full details for i-th most recent (0 = newest)
  server.on("/v1/races", HTTP_GET, [](){
    addNoCacheHeaders(); addCORS();

    if (server.hasArg("index")) {
      uint8_t idx = (uint8_t)server.arg("index").toInt();
      SavedRace r{};
      if (!timing_get_saved(idx, r)) { server.send(404, "application/json", "[]"); return; }
      StaticJsonDocument<2048> d;
      d["seqStart"] = r.seqStart;
      d["greenAt"]  = r.greenAt;
      d["leftCount"]  = r.leftCount;
      d["rightCount"] = r.rightCount;
      d["leftStartTime"]  = r.leftStartTime;
      d["rightStartTime"] = r.rightStartTime;
      JsonArray L = d.createNestedArray("left");
      JsonArray R = d.createNestedArray("right");
      JsonArray LF = d.createNestedArray("leftFaults");
      JsonArray RF = d.createNestedArray("rightFaults");
      for (int i=0;i<r.leftCount;i++){ L.add(r.left[i]);  LF.add(r.leftFaults[i]); }
      for (int i=0;i<r.rightCount;i++){ R.add(r.right[i]); RF.add(r.rightFaults[i]); }
      String out; serializeJson(d,out); server.send(200, "application/json", out);
      return;
    }

    uint8_t limit = server.hasArg("limit") ? (uint8_t)server.arg("limit").toInt() : 10;
    if (limit == 0 || limit > MAX_RACES_SAVED) limit = MAX_RACES_SAVED;
    StaticJsonDocument<4096> d;
    JsonArray arr = d.to<JsonArray>();
    for (uint8_t i=0;i<limit;i++){
      SavedRace r{};
      if (!timing_get_saved(i, r)) break;
      JsonObject o = arr.createNestedObject();
      o["seqStart"]   = r.seqStart;
      o["leftCount"]  = r.leftCount;
      o["rightCount"] = r.rightCount;
    }
    String out; serializeJson(d,out); server.send(200, "application/json", out);
  });

  // Smart static fallthrough: serve any LittleFS file by path (helps for /bg.jpg etc.)
  server.onNotFound([](){
    addNoCacheHeaders(); addCORS();
    if (serve_any_file(server.uri())) return;
    send_not_found();
  });

  server.begin();

  ws.begin();
  ws.onEvent([](uint8_t /*num*/, WStype_t type, uint8_t * /*payload*/, size_t /*length*/){
    switch (type) {
      case WStype_CONNECTED:    wsAnyClients = true; break;
      case WStype_DISCONNECTED: wsAnyClients = (ws.connectedClients() > 0); break;
      default: break;
    }
  });

  Serial.println("[WebApi] HTTP on :80, WS on :81");
}

// =================== Loop tick ===================
void webapi_tick() {
  server.handleClient();
  ws.loop();

  // All WebSocket I/O stays on Core 0. Core 1 only requests a push.
  const bool forcePush = wsPushRequested;
  if (forcePush) wsPushRequested = false;

  unsigned long now = millis();
  if (wsAnyClients && (forcePush || now - lastPushMs >= PUSH_INTERVAL_MS)) {
    lastPushMs = now;
    String j = live_json(forcePush);
    ws.broadcastTXT(j);
    delay(0);
  }
}

void ws_broadcast_live() {
  // This function is called from both cores. Do not touch WebSocketsServer here;
  // simply request that the networking task send a fresh snapshot.
  wsPushRequested = true;
}

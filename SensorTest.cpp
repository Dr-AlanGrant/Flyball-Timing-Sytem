#include "SensorTest.h"
#include "SensorTestProtocol.h"
#include "Config.h"
#include "Timing.h"
#include <WiFi.h>
#include <WiFiUdp.h>
#include <esp_timer.h>
#include <driver/gpio.h>
#include <stdlib.h>

// Share the wired ISR. UDP and comparison logging never feed the scoring queue.

namespace {
WiFiUDP udp;
IPAddress nodeIp;
uint16_t nodePort = FBTEST_NODE_PORT;
bool nodeSeen = false;
bool nodeAcknowledged = false;
uint32_t lastPacketMs = 0;
uint32_t lastModeTxMs = 0;
uint32_t runNumber = 0;
bool raceActive = false;
uint32_t wiredDropped = 0;
uint32_t packetRejected = 0;
uint32_t eventDuplicates = 0;
uint32_t matchedCount = 0;
int64_t largestAbsErrorUs = 0;

// The ISR only timestamps and queues. No WiFi, Serial or heap use in the ISR.
struct WirePulse { int64_t at; uint8_t lane; uint8_t beam; };
static constexpr uint8_t PULSE_QUEUE = 64;
WirePulse pulses[PULSE_QUEUE];
volatile uint8_t pulseIn = 0, pulseOut = 0;
portMUX_TYPE pulseMux = portMUX_INITIALIZER_UNLOCKED;

void IRAM_ATTR queueWire(uint8_t lane, uint8_t beam, int pin) {
  const bool active = gpio_get_level((gpio_num_t)pin) == SENSOR_ACTIVE_HIGH;
  const int64_t t = timing_capture(lane, beam, active);
  if (!active) return;
  portENTER_CRITICAL_ISR(&pulseMux);
  const uint8_t next = (uint8_t)((pulseIn + 1) % PULSE_QUEUE);
  if (next == pulseOut) ++wiredDropped;
  else {
    pulses[pulseIn] = {t, lane, beam};
    pulseIn = next;
  }
  portEXIT_CRITICAL_ISR(&pulseMux);
}
void IRAM_ATTR isrLS() { queueWire(0, FBTEST_START, START_LEFT_PIN); }
void IRAM_ATTR isrLP() { queueWire(0, FBTEST_PASS, EARLY_LEFT_PIN); }
void IRAM_ATTR isrRS() { queueWire(1, FBTEST_START, START_RIGHT_PIN); }
void IRAM_ATTR isrRP() { queueWire(1, FBTEST_PASS, EARLY_RIGHT_PIN); }

bool popWire(WirePulse& out) {
  bool ok = false;
  portENTER_CRITICAL(&pulseMux);
  if (pulseOut != pulseIn) {
    out = pulses[pulseOut];
    pulseOut = (uint8_t)((pulseOut + 1) % PULSE_QUEUE);
    ok = true;
  }
  portEXIT_CRITICAL(&pulseMux);
  return ok;
}

// RAM-only circular event log. Download CSV before reboot or it is lost.
// 640 records should consume under 45 KB; no flash wear or cloud activity.
static constexpr uint16_t MAX_ROWS = 640;
struct Row {
  int64_t wiredUs = 0;
  int64_t rawUs = 0;
  int64_t correctedUs = 0;
  int64_t receivedUs = 0;
  int64_t offsetUs = 0;
  uint32_t run = 0;
  uint32_t seq = 0;
  uint32_t syncAgeMs = 0xFFFFFFFFUL;
  int32_t rttUs = -1;
  uint8_t lane = 0, beam = 0, flags = 0;
};
Row rows[MAX_ROWS];
uint16_t rowStart = 0, rowCount = 0;
uint32_t totalRows = 0;

Row& rowAt(uint16_t logical) {
  return rows[(rowStart + logical) % MAX_ROWS];
}
Row& appendRow(uint8_t lane, uint8_t beam) {
  uint16_t slot;
  if (rowCount < MAX_ROWS) {
    slot = (rowStart + rowCount) % MAX_ROWS;
    ++rowCount;
  } else {
    slot = rowStart;
    rowStart = (rowStart + 1) % MAX_ROWS;
  }
  Row& r = rows[slot];
  r = Row{};
  r.lane = lane;
  r.beam = beam;
  r.run = runNumber;
  ++totalRows;
  return r;
}
void finishMatch(Row& r) {
  ++matchedCount;
  if (r.correctedUs != 0 && r.wiredUs != 0) {
    int64_t error = llabs(r.correctedUs - r.wiredUs);
    if (error > largestAbsErrorUs) largestAbsErrorUs = error;
  }
}
void logWire(const WirePulse& p) {
  // Wireless can occasionally arrive before Core 0 drains the ISR queue.
  // Only compare the LEFT lane: the test node observes left S and P.
  if (p.lane == 0) {
    int best = -1;
    int64_t bestGap = 250001;
    for (uint16_t i = 0; i < rowCount; ++i) {
      Row& r = rowAt(i);
      if (r.lane != p.lane || r.beam != p.beam || r.flags != 2) continue;
      const int64_t reference = r.correctedUs ? r.correctedUs : r.receivedUs;
      const int64_t gap = llabs(reference - p.at);
      if (gap < bestGap) { bestGap = gap; best = i; }
    }
    if (best >= 0 && bestGap <= 250000) {
      Row& r = rowAt(best);
      r.wiredUs = p.at;
      r.flags = 3;
      finishMatch(r);
      return;
    }
  }
  Row& r = appendRow(p.lane, p.beam);
  r.wiredUs = p.at;
  r.flags = 1;
}
void logWireless(const FbTestPacket& p, int64_t received) {
  if (p.sensor > FBTEST_PASS || p.t1 <= 0) { ++packetRejected; return; }
  // Sequence numbers are per-node; reject retransmitted event packets.
  for (uint16_t i = 0; i < rowCount; ++i) {
    Row& r = rowAt(i);
    if ((r.flags & 2) && r.seq == p.sequence && r.rawUs == p.t1) {
      ++eventDuplicates; return;
    }
  }
  int best = -1;
  int64_t bestGap = 250001;
  const int64_t reference = p.t2 ? p.t2 : received;
  for (uint16_t i = 0; i < rowCount; ++i) {
    Row& r = rowAt(i);
    if (r.lane != 0 || r.beam != p.sensor || r.flags != 1) continue;
    const int64_t gap = llabs(reference - r.wiredUs);
    if (gap < bestGap) { bestGap = gap; best = i; }
  }
  Row* result;
  if (best >= 0 && bestGap <= 250000) result = &rowAt(best);
  else result = &appendRow(0, p.sensor);
  Row& r = *result;
  r.rawUs = p.t1;
  r.correctedUs = p.t2;
  r.receivedUs = received;
  r.offsetUs = p.offsetUs;
  r.seq = p.sequence;
  r.rttUs = p.syncRttUs;
  r.syncAgeMs = p.syncAgeMs;
  r.flags |= 2;
  if (r.flags == 3) finishMatch(r);
}
void transmit(FbTestPacket& p) {
  if (!nodeSeen) return;
  p.magic = FBTEST_MAGIC;
  p.version = FBTEST_VERSION;
  udp.beginPacket(nodeIp, nodePort);
  udp.write((const uint8_t*)&p, sizeof(p));
  udp.endPacket();
}
void sendMode() {
  if (!nodeSeen) return;
  FbTestPacket p{};
  p.type = FBTEST_MODE;
  p.sensor = raceActive ? FBTEST_ACTIVE : FBTEST_READY;
  p.run = runNumber;
  transmit(p);
  lastModeTxMs = millis();
}
void processPacket(const FbTestPacket& p, int64_t received, IPAddress from, uint16_t fromPort) {
  if (p.magic != FBTEST_MAGIC || p.version != FBTEST_VERSION) {
    ++packetRejected; return;
  }
  const bool changedPeer = !nodeSeen || from != nodeIp || fromPort != nodePort;
  nodeSeen = true;
  nodeIp = from;
  nodePort = fromPort;
  lastPacketMs = millis();
  if (changedPeer) { nodeAcknowledged = false; sendMode(); }
  if (p.type == FBTEST_SYNC_REQUEST) {
    if (raceActive) {
      // First packet after a restart can arrive during a race: request PAUSE.
      sendMode();  // Also handles a node reboot during a race.
      return;
    }
    FbTestPacket reply = p;
    reply.type = FBTEST_SYNC_REPLY;
    reply.t2 = received;
    reply.t3 = esp_timer_get_time();
    transmit(reply);
  } else if (p.type == FBTEST_EVENT) {
    logWireless(p, received);
  } else if (p.type == FBTEST_MODE_ACK) {
    if (p.sensor == (raceActive ? FBTEST_ACTIVE : FBTEST_READY))
      nodeAcknowledged = true;
  }
}
String summaryJson() {
  uint32_t leftWired = 0, leftWifiOnly = 0, leftPaired = 0, rightWired = 0;
  for (uint16_t i = 0; i < rowCount; ++i) {
    const Row& r = rowAt(i);
    if (r.lane == 1) ++rightWired;
    else if (r.flags == 1) ++leftWired;
    else if (r.flags == 2) ++leftWifiOnly;
    else ++leftPaired;
  }

  const SensorFilterStats ls = timing_get_filter_stats(LEFT_LANE, false);
  const SensorFilterStats lp = timing_get_filter_stats(LEFT_LANE, true);
  const SensorFilterStats rs = timing_get_filter_stats(RIGHT_LANE, false);
  const SensorFilterStats rp = timing_get_filter_stats(RIGHT_LANE, true);

  String s;
  s.reserve(760);
  s += "{\"mode\":\""; s += raceActive ? "RACING" : "READY";
  s += "\",\"nodeRecentlyHeard\":"; s += (nodeSeen && millis()-lastPacketMs<5000) ? "true" : "false";
  s += ",\"nodeIP\":\""; s += nodeSeen ? nodeIp.toString() : ""; s += "\"";
  s += ",\"run\":"; s += runNumber;
  s += ",\"stored\":"; s += rowCount;
  s += ",\"capacity\":"; s += MAX_ROWS;
  s += ",\"totalLogged\":"; s += totalRows;
  s += ",\"matchedTotal\":"; s += matchedCount;
  s += ",\"leftWiredOnly\":"; s += leftWired;
  s += ",\"leftWirelessOnly\":"; s += leftWifiOnly;
  s += ",\"leftMatched\":"; s += leftPaired;
  s += ",\"rightWired\":"; s += rightWired;
  char maxErrorText[32];
  snprintf(maxErrorText, sizeof(maxErrorText), "%lld", (long long)largestAbsErrorUs);
  s += ",\"maxAbsErrorUs\":"; s += maxErrorText;
  s += ",\"scoringQueueDrops\":"; s += timing_drops();
  s += ",\"wiredQueueDrops\":"; s += wiredDropped;
  s += ",\"rejectedPackets\":"; s += packetRejected;
  s += ",\"duplicateEvents\":"; s += eventDuplicates;

  s += ",\"stableFilterMs\":"; s += timing_sensor_filter_ms();
  auto addStats = [&](const char* name, const SensorFilterStats& st) {
    s += ",\""; s += name; s += "\":{";
    s += "\"raw\":"; s += st.rawEdges;
    s += ",\"accepted\":"; s += st.acceptedEdges;
    s += ",\"glitches\":"; s += st.rejectedGlitches;
    s += ",\"holdoff\":"; s += st.holdoffSuppressed;
    s += "}";
  };
  addStats("leftStartFilter", ls);
  addStats("leftPassFilter", lp);
  addStats("rightStartFilter", rs);
  addStats("rightPassFilter", rp);

  s += "}";
  return s;
}

void serveCSV(WebServer& server) {
  if (raceActive) {
    server.send(409, "text/plain", "End the race before downloading the log.");
    return;
  }
  server.sendHeader("Cache-Control","no-store");
  server.sendHeader("Content-Disposition","attachment; filename=flyball-sensor-test.csv");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/csv", "");
  server.sendContent("row,run,lane,sensor,status,wired_us,sensor_raw_us,sensor_corrected_us,wifi_received_us,offset_us,sync_rtt_us,sync_age_ms,error_us,delivery_lag_us,event_seq\n");
  char line[300];
  for (uint16_t i=0;i<rowCount;i++) {
    const Row& r=rowAt(i);
    const int64_t err = r.flags==3 && r.correctedUs ? (r.correctedUs-r.wiredUs) : 0;
    const int64_t lag = r.flags==3 ? (r.receivedUs-r.wiredUs) : 0;
    snprintf(line,sizeof(line),
      "%lu,%lu,%s,%s,%s,%lld,%lld,%lld,%lld,%lld,%ld,%lu,%lld,%lld,%lu\n",
      (unsigned long)(totalRows-rowCount+i+1),
      (unsigned long)r.run, r.lane==0?"LEFT":"RIGHT",
      r.beam==FBTEST_START?"START":"PASS",
      r.flags==3?"MATCHED":(r.flags==1?"WIRED_ONLY":"WIRELESS_ONLY"),
      (long long)r.wiredUs,(long long)r.rawUs,(long long)r.correctedUs,
      (long long)r.receivedUs,(long long)r.offsetUs,(long)r.rttUs,
      (unsigned long)r.syncAgeMs,(long long)err,(long long)lag,
      (unsigned long)r.seq);
    server.sendContent(line);
    if ((i % 16)==0) delay(0);
  }
  server.sendContent("");
}
const char PAGE[] PROGMEM = R"HTML(
<!doctype html><html lang="en"><head><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Flyball sensor test</title><style>
body{font:16px system-ui,sans-serif;max-width:800px;margin:30px auto;padding:0 15px;color:#17212b}
pre{background:#f3f6f8;padding:16px;border-radius:8px;overflow:auto;font-size:14px}
a{color:#1465a5} .note{color:#555}</style></head><body>
<h2>Sensor timestamp comparison</h2>
<p>Wired scoring with passive Wi-Fi comparison. <a href="/v1/timing.csv">Download timing decisions after End</a></p>
<pre id="status">Reading test status...</pre>
<p><a href="/v1/sensor-test.csv">Download all retained events (CSV)</a></p>
<p class="note">CSV download is disabled while racing. Rows are stored in RAM only and the oldest
records roll off when full. Export before power-off. Left lane START and PASS have wireless
comparisons; both lanes have wired timestamps.</p>
<p><a href="/">Return to flyball controller</a></p>
<script>
async function refresh(){try{
const r=await fetch('/v1/sensor-test',{cache:'no-store'});
document.getElementById('status').textContent=JSON.stringify(await r.json(),null,2);
}catch(e){document.getElementById('status').textContent='Status unavailable: '+e;}}
refresh();setInterval(refresh,2000);
</script></body></html>
)HTML";
} // namespace

void sensor_test_begin() {
  if (!udp.begin(FBTEST_MASTER_PORT)) Serial.println("[SENSORTEST] UDP bind FAILED");
  else Serial.printf("[SENSORTEST] UDP master port %u; logging left and right START/PASS\n", FBTEST_MASTER_PORT);
  const int interruptEdge = CHANGE;
  attachInterrupt(digitalPinToInterrupt(START_LEFT_PIN), isrLS, interruptEdge);
  attachInterrupt(digitalPinToInterrupt(EARLY_LEFT_PIN), isrLP, interruptEdge);
  attachInterrupt(digitalPinToInterrupt(START_RIGHT_PIN), isrRS, interruptEdge);
  attachInterrupt(digitalPinToInterrupt(EARLY_RIGHT_PIN), isrRP, interruptEdge);
}

void sensor_test_tick() {
  // A racing countdown counts as ACTIVE; freeze syncing before GREEN.
  const RaceState state = race.state;
  const bool active = (state==RS_COUNTDOWN || state==RS_GREEN || state==RS_RUNNING);
  if (active != raceActive) {
    raceActive = active;
    if (active) ++runNumber;
    nodeAcknowledged = false;
    sendMode();
    Serial.printf("[SENSORTEST] %s run=%lu\n",
                  active?"CLOCK FREEZE":"SYNC ENABLED",(unsigned long)runNumber);
  }
  if (nodeSeen && !nodeAcknowledged && millis()-lastModeTxMs>300) sendMode();

  WirePulse pulse;
  for (int i=0;i<32 && popWire(pulse);i++) logWire(pulse);

  // Never block the existing HTTP/WebSocket service to wait for packets.
  for (int i=0;i<8;i++) {
    const int n=udp.parsePacket();
    if (!n) break;
    const int64_t received=esp_timer_get_time();
    IPAddress from=udp.remoteIP();
    uint16_t port=udp.remotePort();
    FbTestPacket p{};
    if (n==(int)sizeof(p) && udp.read((uint8_t*)&p,sizeof(p))==(int)sizeof(p))
      processPacket(p,received,from,port);
    else {
      ++packetRejected;
      while (udp.available()) udp.read();
    }
  }
}

void sensor_test_register_routes(WebServer& server) {
  server.on("/v1/timing.csv", HTTP_GET, [&server]() {
    server.sendHeader("Cache-Control", "no-store");
    timing_csv(server);
  });
  server.on("/sensor-test",HTTP_GET,[&server](){
    server.sendHeader("Cache-Control","no-store");
    server.send_P(200,"text/html",PAGE);
  });
  server.on("/v1/sensor-test",HTTP_GET,[&server](){
    server.sendHeader("Cache-Control","no-store");
    server.send(200,"application/json",summaryJson());
  });
  server.on("/v1/sensor-test.csv",HTTP_GET,[&server](){serveCSV(server);});
}

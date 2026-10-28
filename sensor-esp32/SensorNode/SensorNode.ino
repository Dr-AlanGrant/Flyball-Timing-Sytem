/*
  Flyball left-lane WiFi sensor TEST NODE. Arduino IDE: ESP32 Dev Module.
  Two passive optocoupler outputs connect to GPIO32 (START) and GPIO33 (PASS).
  Original hardwired sensor path stays connected and authoritative.

  The node uses the timer in its OWN ESP32 to timestamp both beams.
  While READY, it estimates the offset between that timer and the tree timer
  with four-timestamp UDP exchanges. While ACTIVE it freezes that offset.
  Events include raw time, offset-corrected time, RTT and sync age.
  A raw beam activation must remain active for 10 ms before it is transmitted;
  the transmitted timestamp remains the FIRST edge, so filtering adds no offset.

  Adjust WIFI_SSID / WIFI_PASSWORD below to match the TREE AP settings.
  Open Serial Monitor at 115200 to see connection and sync diagnostics.
*/
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <esp_timer.h>
#include <driver/gpio.h>
#include <stdlib.h>

static const char* WIFI_SSID = "FlyballAP1";      // CHANGE if tree's AP SSID differs
static const char* WIFI_PASSWORD = "flyball1";   // CHANGE if tree's AP password differs
static constexpr uint8_t START_OPTO_PIN = 32;
static constexpr uint8_t PASS_OPTO_PIN = 33;
static constexpr int64_t SENSOR_STABLE_US = 10000; // 10 ms, timestamp remains first edge
static constexpr uint32_t MAGIC = 0x31544246UL;
static constexpr uint8_t VERSION = 1;
static constexpr uint16_t MASTER_PORT = 39321, NODE_PORT = 39322;
enum : uint8_t { SYNC_REQUEST=1, SYNC_REPLY=2, EVENT=3, MODE=4, MODE_ACK=5 };
enum : uint8_t { START_BEAM=0, PASS_BEAM=1 };
enum : uint8_t { READY=0, ACTIVE=1 };

// Must match SensorTestProtocol.h in the tree firmware exactly.
#pragma pack(push,1)
struct Packet {
  uint32_t magic = MAGIC;
  uint8_t version = VERSION;
  uint8_t type = 0;
  uint8_t sensor = 0;
  uint8_t reserved = 0;
  uint32_t sequence = 0;
  uint32_t run = 0;
  int64_t t1 = 0;
  int64_t t2 = 0;
  int64_t t3 = 0;
  int64_t offsetUs = 0;
  int32_t syncRttUs = -1;
  uint32_t syncAgeMs = 0xFFFFFFFFUL;
};
#pragma pack(pop)
static_assert(sizeof(Packet)==56,"Packet layout mismatch");

WiFiUDP udp;
IPAddress masterIp;
bool udpStarted = false;
bool syncEnabled = true;
bool haveSync = false;
uint32_t runNumber = 0, nextSyncSeq = 1, nextEventSeq = 1;
uint32_t lastSyncTxMs = 0, lastConnectMs = 0, lastDebugMs = 0;
int64_t currentOffsetUs = 0, lastGoodSyncAtUs = 0;
int32_t currentRttUs = -1;
uint32_t sentEvents = 0, droppedEvents = 0, rejectedSyncs = 0;
uint32_t rawActivations[2] = {0,0};
uint32_t acceptedActivations[2] = {0,0};
uint32_t rejectedGlitches[2] = {0,0};

struct ClockSample { int64_t offset, midpoint; int32_t rtt; bool valid; };
ClockSample samples[16];
uint8_t sampleIndex = 0;

struct BeamTransition {
  int64_t timestamp;
  uint8_t sensor;
  bool active;
};
static constexpr uint8_t QUEUE_LENGTH = 64;
BeamTransition transitions[QUEUE_LENGTH];
volatile uint8_t eventHead = 0, eventTail = 0;
portMUX_TYPE eventMux = portMUX_INITIALIZER_UNLOCKED;

struct PendingBeam {
  bool pending = false;
  int64_t firstActiveUs = 0;
};
PendingBeam pendingBeam[2];

void IRAM_ATTR queueTransition(uint8_t beam, uint8_t pin) {
  const int64_t t = esp_timer_get_time();
  const bool active = (gpio_get_level((gpio_num_t)pin) == 0); // opto output active LOW
  portENTER_CRITICAL_ISR(&eventMux);
  const uint8_t next=(uint8_t)((eventHead+1)%QUEUE_LENGTH);
  if (next==eventTail) ++droppedEvents;
  else {
    transitions[eventHead]={t,beam,active};
    eventHead=next;
  }
  portEXIT_CRITICAL_ISR(&eventMux);
}
void IRAM_ATTR onStart() { queueTransition(START_BEAM,START_OPTO_PIN); }
void IRAM_ATTR onPass() { queueTransition(PASS_BEAM,PASS_OPTO_PIN); }

bool popTransition(BeamTransition& e) {
  bool ok=false;
  portENTER_CRITICAL(&eventMux);
  if (eventTail!=eventHead) {
    e=transitions[eventTail];
    eventTail=(uint8_t)((eventTail+1)%QUEUE_LENGTH);
    ok=true;
  }
  portEXIT_CRITICAL(&eventMux);
  return ok;
}


void sendPacket(const Packet& p) {
  if (!udpStarted || WiFi.status()!=WL_CONNECTED) return;
  udp.beginPacket(masterIp,MASTER_PORT);
  udp.write((const uint8_t*)&p,sizeof(p));
  udp.endPacket();
}
void sendModeAck(uint8_t mode) {
  Packet ack{};
  ack.type=MODE_ACK;
  ack.sensor=mode;
  ack.run=runNumber;
  sendPacket(ack);
}

void updateClockEstimate() {
  int32_t minRtt=INT32_MAX;
  for (const ClockSample& s:samples)
    if (s.valid && s.rtt<minRtt) minRtt=s.rtt;
  if (minRtt==INT32_MAX) return;

  // Median of the lowest-delay samples, not the average of ALL network delays.
  int64_t offsets[16];
  int count=0;
  int64_t latestMidpoint=0;
  for (const ClockSample& s:samples) {
    if (!s.valid || s.rtt > minRtt+1000) continue;
    offsets[count++]=s.offset;
    if (s.midpoint>latestMidpoint) latestMidpoint=s.midpoint;
  }
  if (!count) return;
  for (int i=1;i<count;i++) {
    int64_t v=offsets[i];
    int j=i-1;
    while (j>=0 && offsets[j]>v) {offsets[j+1]=offsets[j];--j;}
    offsets[j+1]=v;
  }
  currentOffsetUs=offsets[count/2];
  currentRttUs=minRtt;
  lastGoodSyncAtUs=latestMidpoint;
  haveSync=true;
}

void processSyncReply(const Packet& p, int64_t t4) {
  if (!syncEnabled || p.t1<=0 || p.t2<=0 || p.t3<=0 || t4<=p.t1) return;
  // Four timestamps: node t1, tree t2/t3, node t4.
  const int64_t networkRtt=(t4-p.t1)-(p.t3-p.t2);
  if (networkRtt<0 || networkRtt>50000) {++rejectedSyncs;return;}
  const int64_t offset=((p.t2-p.t1)+(p.t3-t4))/2; // tree - node
  samples[sampleIndex]={offset,(p.t1+t4)/2,(int32_t)networkRtt,true};
  sampleIndex=(uint8_t)((sampleIndex+1)%16);
  updateClockEstimate();
}

void readPackets() {
  for(int i=0;i<8;i++) {
    const int len=udp.parsePacket();
    if (!len) break;
    const int64_t received=esp_timer_get_time();
    Packet p{};
    if (len==(int)sizeof(p) && udp.read((uint8_t*)&p,sizeof(p))==(int)sizeof(p) &&
        p.magic==MAGIC && p.version==VERSION) {
      if (p.type==MODE) {
        const bool wasEnabled=syncEnabled;
        syncEnabled=(p.sensor==READY);
        runNumber=p.run;
        if (wasEnabled!=syncEnabled)
          Serial.printf("[NODE] %s (run %lu) offset=%lld us, RTT=%ld us\n",
            syncEnabled?"READY / syncing":"ACTIVE / clock frozen",
            (unsigned long)runNumber,(long long)currentOffsetUs,(long)currentRttUs);
        sendModeAck(p.sensor);
      } else if (p.type==SYNC_REPLY) {
        processSyncReply(p,received);
      }
    } else {
      while(udp.available()) udp.read();
    }
  }
}

void sendValidatedEvent(uint8_t sensor, int64_t timestamp) {
  Packet p{};
  p.type=EVENT;
  p.sensor=sensor;
  p.sequence=nextEventSeq++;
  p.run=runNumber;
  p.t1=timestamp; // first raw edge, even though acceptance occurs 10 ms later
  p.t2=haveSync ? timestamp+currentOffsetUs : 0;
  p.offsetUs=haveSync ? currentOffsetUs : 0;
  p.syncRttUs=currentRttUs;
  p.syncAgeMs=haveSync ? (uint32_t)((esp_timer_get_time()-lastGoodSyncAtUs)/1000)
                       : 0xFFFFFFFFUL;
  sendPacket(p);
  ++sentEvents;
  ++acceptedActivations[sensor];
}

void processSensorTransitions() {
  BeamTransition e;
  for (int i=0;i<32 && popTransition(e);i++) {
    PendingBeam& P=pendingBeam[e.sensor];

    if (e.active) {
      ++rawActivations[e.sensor];
      if (!P.pending) {
        P.pending=true;
        P.firstActiveUs=e.timestamp;
      }
      continue;
    }

    if (!P.pending) continue;

    const int64_t heldUs=e.timestamp-P.firstActiveUs;
    if (heldUs < SENSOR_STABLE_US) {
      ++rejectedGlitches[e.sensor];
      P.pending=false;
      P.firstActiveUs=0;
    } else {
      // If the main loop was delayed, an inactive transition can still prove
      // that the beam was continuously active for the full validation window.
      sendValidatedEvent(e.sensor,P.firstActiveUs);
      P.pending=false;
      P.firstActiveUs=0;
    }
  }

  const int64_t now=esp_timer_get_time();
  for (uint8_t sensor=0;sensor<2;sensor++) {
    PendingBeam& P=pendingBeam[sensor];
    if (!P.pending || now-P.firstActiveUs<SENSOR_STABLE_US) continue;

    const uint8_t pin=(sensor==START_BEAM)?START_OPTO_PIN:PASS_OPTO_PIN;
    if (digitalRead(pin)==LOW) {
      sendValidatedEvent(sensor,P.firstActiveUs);
      P.pending=false;
      P.firstActiveUs=0;
    }
  }
}


void sendSync() {
  if (!syncEnabled || WiFi.status()!=WL_CONNECTED ||
      millis()-lastSyncTxMs<200) return;
  lastSyncTxMs=millis();
  Packet p{};
  p.type=SYNC_REQUEST;
  p.sequence=nextSyncSeq++;
  p.t1=esp_timer_get_time();
  sendPacket(p);
}

void connectWifi() {
  if (WiFi.status()==WL_CONNECTED) {
    if (!udpStarted) {
      masterIp=WiFi.gatewayIP(); // AP's gateway, not a hardcoded 192.168.4.1
      udpStarted=udp.begin(NODE_PORT);
      Serial.printf("[NODE] IP=%s tree=%s UDP=%s\n",
        WiFi.localIP().toString().c_str(),masterIp.toString().c_str(),
        udpStarted?"OK":"FAILED");
    }
    return;
  }
  if (udpStarted) { udp.stop();udpStarted=false; }
  if (millis()-lastConnectMs<3000) return;
  lastConnectMs=millis();
  Serial.println("[NODE] Connecting to tree AP...");
  WiFi.disconnect(false);
  WiFi.begin(WIFI_SSID,WIFI_PASSWORD);
}

void setup() {
  Serial.begin(115200);
  delay(100);
  // Optocoupler transistor collector -> pin; emitter -> node GND.
  // An activated optocoupler sinks the pin LOW, so detect FALLING edges.
  pinMode(START_OPTO_PIN,INPUT_PULLUP);
  pinMode(PASS_OPTO_PIN,INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(START_OPTO_PIN),onStart,CHANGE);
  attachInterrupt(digitalPinToInterrupt(PASS_OPTO_PIN),onPass,CHANGE);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  Serial.println("[NODE] Flyball left-lane START/PASS WiFi timestamp tester");
  connectWifi();
}

void loop() {
  connectWifi();
  if (udpStarted && WiFi.status()==WL_CONNECTED) {
    readPackets();
    processSensorTransitions();
    sendSync();
  } else {
    // Do not pretend disconnected events were delivered. Discard transitions
    // and cancel any partially validated beam activation.
    BeamTransition discarded;
    while(popTransition(discarded)) ++droppedEvents;
    pendingBeam[START_BEAM]=PendingBeam{};
    pendingBeam[PASS_BEAM]=PendingBeam{};
  }
  if (millis()-lastDebugMs>=5000) {
    lastDebugMs=millis();
    Serial.printf("[NODE] mode=%s sync=%s offset=%lldus rtt=%ldus sent=%lu drops=%lu rejectedSync=%lu "
                  "START raw/ok/glitch=%lu/%lu/%lu PASS raw/ok/glitch=%lu/%lu/%lu\n",
      syncEnabled?"READY":"ACTIVE",haveSync?"YES":"NO",
      (long long)currentOffsetUs,(long)currentRttUs,
      (unsigned long)sentEvents,(unsigned long)droppedEvents,
      (unsigned long)rejectedSyncs,
      (unsigned long)rawActivations[START_BEAM],
      (unsigned long)acceptedActivations[START_BEAM],
      (unsigned long)rejectedGlitches[START_BEAM],
      (unsigned long)rawActivations[PASS_BEAM],
      (unsigned long)acceptedActivations[PASS_BEAM],
      (unsigned long)rejectedGlitches[PASS_BEAM]);
  }
  delay(1);
}
// LoRa chained sync v3: root (0) <-> relay (1) <-> leaf (2).
// Hardware: Seeed XIAO ESP32-C6 + Wio-SX1262 V1.0 / RadioLib.
// Timestamps: DIO1 TX_DONE/RX_DONE; must still measure/calibrate TDOA error.
// Single SX1262 per node => half-duplex. Fixed 2-hop topology, no dynamic mesh.
#include <Arduino.h>
#include <SPI.h>
#include <RadioLib.h>
#include <esp_timer.h>
#include "protocol.h"
#include "sync_math.h"
#include "clock_discipline.h"
#include "chain_time.h"

#ifndef NODE_ID
#error "Set NODE_ID=0 (root), 1 (relay), 2 (leaf)"
#endif
static_assert(NODE_ID >= 0 && NODE_ID <= 2, "NODE_ID must be 0..2");
static constexpr int PARENT_ID = NODE_ID == 0 ? -1 : NODE_ID - 1;
static constexpr int CHILD_ID = NODE_ID < 2 ? NODE_ID + 1 : -1;

#ifdef HW_XIAO_C6
static constexpr int PIN_SCK=19, PIN_MISO=20, PIN_MOSI=18;
static constexpr int PIN_NSS=22, PIN_DIO1=1, PIN_RST=2, PIN_BUSY=21;
static constexpr int PIN_RF_SWITCH=23;
#else
static constexpr int PIN_SCK=7, PIN_MISO=8, PIN_MOSI=9;
static constexpr int PIN_NSS=41, PIN_DIO1=39, PIN_RST=42, PIN_BUSY=40;
static constexpr int PIN_RF_SWITCH=38;
#endif

SX1262 radio = new Module(PIN_NSS, PIN_DIO1, PIN_RST, PIN_BUSY);
volatile bool irqPending = false;
volatile int64_t irqAtUs = 0;
void IRAM_ATTR onDio1() {
  irqAtUs = esp_timer_get_time();
  irqPending = true;
}

enum RadioState : uint8_t { RADIO_IDLE, RADIO_RX, RADIO_TX };
enum TxPurpose : uint8_t { TX_NONE, TX_REQUEST, TX_REPLY, TX_FOLLOWUP, TX_EVENT, TX_FORWARD };
RadioState radioState = RADIO_IDLE;
TxPurpose txPurpose = TX_NONE;
int64_t txStartedUs = 0;

static constexpr int64_t TURNAROUND_US = 40000LL;
static constexpr int64_t SYNC_PERIOD_US = 60000000LL;
static constexpr int64_t EVENT_PERIOD_US = 60000000LL;
static constexpr int64_t EXCHANGE_TIMEOUT_US = 3000000LL;
static constexpr int64_t TX_TIMEOUT_US = 1500000LL;

ClockDiscipline upstreamModel; // NODE 1: local -> root; NODE 2: local -> relay.
uint16_t nextSeq = 0;
int64_t nextSyncDueUs = 3000000LL + NODE_ID * 9000000LL;
int64_t nextEventDueUs = 45000000LL + NODE_ID * 6000000LL;
int64_t lastCorrectionUs = 0;

struct ClientExchange {
  uint16_t seq = 0;
  int64_t startedUs = 0;
  int64_t t1 = 0; // child's TX_DONE
  int64_t t2 = 0; // parent's RX_DONE, carried in reply
  int64_t t4 = 0; // child's RX_DONE of reply
  bool gotReply = false;
} client;

struct ServerExchange {
  bool replyQueued = false;
  bool followupQueued = false;
  uint8_t child = 0;
  uint16_t seq = 0;
  int64_t t2 = 0;
  int64_t t3 = 0;
  int64_t replyDueUs = 0;
  int64_t followupDueUs = 0;
} server;

// Relay event queue: preserve original event timestamp and origin ID.
static constexpr uint8_t FORWARD_QUEUE_CAPACITY = 8;
Frame forwardQueue[FORWARD_QUEUE_CAPACITY] = {};
uint8_t forwardHead = 0, forwardCount = 0;

void clearClient() { client = ClientExchange{}; }

bool serverBusy() {
  return server.replyQueued || server.followupQueued ||
         txPurpose == TX_REPLY || txPurpose == TX_FOLLOWUP;
}

void armReceive() {
  digitalWrite(PIN_RF_SWITCH, HIGH);
  noInterrupts(); irqPending = false; interrupts();
  radioState = RADIO_RX;
  int16_t s = radio.startReceive();
  if (s != RADIOLIB_ERR_NONE) {
    radioState = RADIO_IDLE;
    Serial.printf("RX start error=%d\n", s);
  }
}

bool startSend(Frame& f, TxPurpose purpose) {
  if (radioState != RADIO_RX) return false;
  int16_t s = radio.standby();
  if (s != RADIOLIB_ERR_NONE) {
    Serial.printf("Standby error=%d\n", s);
    return false;
  }
  digitalWrite(PIN_RF_SWITCH, LOW);
  noInterrupts(); irqPending = false; interrupts();
  txPurpose = purpose;
  radioState = RADIO_TX;
  txStartedUs = esp_timer_get_time();
  s = radio.startTransmit(reinterpret_cast<uint8_t*>(&f), sizeof(f));
  if (s != RADIOLIB_ERR_NONE) {
    Serial.printf("TX start error=%d purpose=%u\n", s, unsigned(purpose));
    txPurpose = TX_NONE;
    radioState = RADIO_IDLE;
    armReceive();
    return false;
  }
  return true;
}

void enqueueForward(const Frame& f) {
  if (forwardCount == FORWARD_QUEUE_CAPACITY) {
    Serial.printf("FORWARD queue full; lost node=%u seq=%u\n", f.src, f.seq);
    return;
  }
  const uint8_t tail = (forwardHead + forwardCount) % FORWARD_QUEUE_CAPACITY;
  forwardQueue[tail] = f;
  ++forwardCount;
}

void handleReceived(const Frame& f, int64_t rxAtUs) {
  if (!validFrame(f) || f.dst != NODE_ID) return;

  // Serve sync requests from our DIRECT child only (root serves 1; relay serves 2).
  if (CHILD_ID >= 0 && f.type == SYNC_REQ && f.src == CHILD_ID) {
    // Relay cannot answer its child while awaiting a reply from its parent.
    if (serverBusy() || (NODE_ID == 1 && client.seq != 0)) {
      Serial.printf("BUSY child=%u seq=%u\n", f.src, f.seq);
      return;
    }
    server.child = f.src;
    server.seq = f.seq;
    server.t2 = rxAtUs;
    server.replyDueUs = esp_timer_get_time() + TURNAROUND_US;
    server.replyQueued = true;
    Serial.printf("SYNC_REQ RX_DONE parent=%d child=%u seq=%u\n",
                  NODE_ID, f.src, f.seq);
    return;
  }

  // Receive 2-hop parent->child synchronization replies.
  if (PARENT_ID >= 0 && client.seq != 0 && f.src == PARENT_ID && f.seq == client.seq) {
    if (f.type == SYNC_REPLY && client.t1 != 0) {
      client.t2 = f.t2;
      client.t4 = rxAtUs;
      client.gotReply = true;
      Serial.printf("SYNC_REPLY RX_DONE node=%d from=%u seq=%u\n",
                    NODE_ID, f.src, f.seq);
      return;
    }
    if (f.type == SYNC_FOLLOWUP && client.gotReply && client.t1 != 0 && f.t3 > 0) {
      const SyncEstimate m = estimateSync(client.t1, client.t2, f.t3, client.t4);
      const int64_t rtt = m.rtt_us;
      if (rtt < -10000 || rtt > 100000) {
        Serial.printf("REJECT node=%d seq=%u rtt_est=%lld us\n",
                      NODE_ID, f.seq, (long long)rtt);
      } else if (upstreamModel.add(client.t4, m.offset_us, rtt < 0 ? 0 : rtt)) {
        lastCorrectionUs = client.t4;
        Serial.printf("SYNC_CHAIN stratum=%d parent=%d seq=%u offset=%lld us "
                      "drift=%.2f ppm rtt_est=%lld us samples=%u (UNCALIBRATED)\n",
                      NODE_ID, PARENT_ID, f.seq, (long long)upstreamModel.offsetAt(client.t4),
                      upstreamModel.offsetSlopePpm(), (long long)rtt,
                      (unsigned)upstreamModel.sampleCount());
      }
      clearClient();
      return;
    }
  }

#if NODE_ID == 0
  if (f.type == TEST_EVENT && f.src == 1) {
    Serial.printf("EVENT_DIRECT src=1 seq=%u root_us=%lld raw_us=%lld age_ms=%lld\n",
                  f.seq, (long long)f.t2, (long long)f.t1,
                  (long long)((f.t1 - f.t3)/1000));
  } else if (f.type == FORWARDED_EVENT && f.src == 2) {
    Serial.printf("EVENT_2HOP src=2 via=1 seq=%u root_us=%lld leaf_raw_us=%lld "
                  "leaf_sync_age_ms=%lld\n", f.seq,
                  (long long)f.t2, (long long)f.t1, (long long)(f.t3 / 1000));
  }
#elif NODE_ID == 1
  if (f.type == TEST_EVENT && f.src == 2) {
    const int64_t now = esp_timer_get_time();
    if (!upstreamModel.fresh(now) || !validSyncAge(f.t1, f.t3)) {
      Serial.printf("DROP_LEAF_EVENT node=2 seq=%u stale_sync\n", f.seq);
      return;
    }
    Frame forwarded = makeFrame(FORWARDED_EVENT, 2, 0, f.seq);
    forwarded.t1 = f.t1; // original node2 raw timestamp (for diagnostics)
    forwarded.t2 = relayToRootTime(upstreamModel, f.t2); // node2->node1->node0
    forwarded.t3 = f.t1 - f.t3; // age of leaf's sync, not another timestamp
    enqueueForward(forwarded);
    Serial.printf("RELAY queued node=2 seq=%u relay_us=%lld root_us=%lld\n",
                  f.seq, (long long)f.t2, (long long)forwarded.t2);
  }
#endif
}

void onTxDone(TxPurpose purpose, int64_t atUs) {
  if (purpose == TX_REQUEST) {
    client.t1 = atUs;
    Serial.printf("SYNC_REQ TX_DONE node=%d parent=%d seq=%u\n",
                  NODE_ID, PARENT_ID, client.seq);
  } else if (purpose == TX_REPLY) {
    server.t3 = atUs;
    server.followupDueUs = esp_timer_get_time() + TURNAROUND_US;
    server.followupQueued = true;
    Serial.printf("SYNC_REPLY TX_DONE parent=%d child=%u seq=%u\n",
                  NODE_ID, server.child, server.seq);
  } else if (purpose == TX_FOLLOWUP) {
    Serial.printf("SYNC_FOLLOWUP TX_DONE parent=%d child=%u seq=%u\n",
                  NODE_ID, server.child, server.seq);
    server.child = 0;
  } else if (purpose == TX_FORWARD) {
    Serial.printf("FORWARD TX_DONE node=2 via=1\n");
  }
}

void pollRadio() {
  if (!irqPending) return;
  noInterrupts();
  const int64_t atUs = irqAtUs;
  irqPending = false;
  interrupts();
  if (radioState == RADIO_TX) {
    const TxPurpose purpose = txPurpose;
    const int16_t s = radio.finishTransmit();
    radioState = RADIO_IDLE;
    txPurpose = TX_NONE;
    if (s == RADIOLIB_ERR_NONE) onTxDone(purpose, atUs);
    else Serial.printf("TX finish error=%d\n", s);
    armReceive();
  } else if (radioState == RADIO_RX) {
    Frame f = {};
    const size_t len = radio.getPacketLength();
    const int16_t s = len == sizeof(f) ?
      radio.readData(reinterpret_cast<uint8_t*>(&f), sizeof(f)) : -999;
    radioState = RADIO_IDLE;
    if (s == RADIOLIB_ERR_NONE) handleReceived(f, atUs);
    else Serial.printf("RX invalid len=%u status=%d\n", unsigned(len), s);
    armReceive();
  }
}

void setup() {
  Serial.begin(115200);
  delay(1200);
  Serial.printf("NODE_ID=%d stratum=%d parent=%d child=%d chain v3\n",
                NODE_ID, NODE_ID, PARENT_ID, CHILD_ID);
  pinMode(PIN_RF_SWITCH, OUTPUT);
  digitalWrite(PIN_RF_SWITCH, HIGH);
  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI, PIN_NSS);
  const int16_t s = radio.begin(868.0, 125.0, 7, 5, 0x12, 10, 8, 1.8);
  if (s != RADIOLIB_ERR_NONE) {
    Serial.printf("Radio init failed=%d\n", s);
    while (true) delay(1000);
  }
  radio.setDio1Action(onDio1);
  armReceive();
  Serial.println("Radio ready chain v3");
}

void loop() {
  pollRadio();
  const int64_t now = esp_timer_get_time();
  if (radioState == RADIO_TX && now - txStartedUs > TX_TIMEOUT_US) {
    Serial.printf("TX timeout purpose=%u\n", unsigned(txPurpose));
    radio.standby();
    radioState = RADIO_IDLE;
    txPurpose = TX_NONE;
    armReceive();
  }

  // Finish any child handshake first; do not interrupt a 3-frame exchange.
  if (CHILD_ID >= 0 && radioState == RADIO_RX) {
    if (server.replyQueued && now >= server.replyDueUs) {
      Frame reply = makeFrame(SYNC_REPLY, NODE_ID, server.child, server.seq);
      reply.t2 = server.t2;
      if (startSend(reply, TX_REPLY)) server.replyQueued = false;
    } else if (server.followupQueued && now >= server.followupDueUs) {
      Frame followup = makeFrame(SYNC_FOLLOWUP, NODE_ID, server.child, server.seq);
      followup.t3 = server.t3;
      if (startSend(followup, TX_FOLLOWUP)) server.followupQueued = false;
    }
  }

#if NODE_ID != 0
  if (client.seq != 0 && now - client.startedUs > EXCHANGE_TIMEOUT_US) {
    Serial.printf("SYNC timeout node=%d seq=%u\n", NODE_ID, client.seq);
    clearClient();
  }

  // Relay does not initiate an upstream request during a child's handshake.
  if (now >= nextSyncDueUs && client.seq == 0 && !serverBusy() &&
      radioState == RADIO_RX) {
    nextSyncDueUs = now + SYNC_PERIOD_US;
    client.seq = ++nextSeq;
    client.startedUs = now;
    Frame req = makeFrame(SYNC_REQ, NODE_ID, PARENT_ID, client.seq);
    if (!startSend(req, TX_REQUEST)) clearClient();
  }
#endif

#if NODE_ID == 1
  // Forward leaf events first. Queue prevents losing data if radio is busy.
  if (forwardCount && client.seq == 0 && !serverBusy() && radioState == RADIO_RX) {
    if (startSend(forwardQueue[forwardHead], TX_FORWARD)) {
      forwardHead = (forwardHead + 1) % FORWARD_QUEUE_CAPACITY;
      --forwardCount;
    }
  }
#endif

#if NODE_ID != 0
  // Synthetic test event: replace 'now' with sample timestamp from microphone.
  if (now >= nextEventDueUs && client.seq == 0 && !serverBusy() &&
      radioState == RADIO_RX && upstreamModel.fresh(now)) {
    Frame evt = makeFrame(TEST_EVENT, NODE_ID, PARENT_ID, ++nextSeq);
    evt.t1 = now; // raw local time of synthetic event
    evt.t2 = upstreamModel.corrected(now); // root time for relay; relay time for leaf
    evt.t3 = lastCorrectionUs;
    if (startSend(evt, TX_EVENT)) {
      nextEventDueUs = now + EVENT_PERIOD_US;
      Serial.printf("TEST_EVENT node=%d to=%d seq=%u\n", NODE_ID, PARENT_ID, evt.seq);
    }
  }
#endif
  delay(1);
}

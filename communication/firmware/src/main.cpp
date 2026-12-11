// LoRa v4: chained radio clock sync (0<-1<-2) + reliable envelope transport.
// Target: XIAO ESP32-C6 + Wio-SX1262 V1.0. One half-duplex LoRa radio/node.
// Time error is uncalibrated; a successful LoRa transfer is NOT a TDOA accuracy proof.
#include <Arduino.h>
#include <SPI.h>
#include <RadioLib.h>
#include <esp_timer.h>
#include <esp_system.h>
#include <cstring>
#include <cstdio>
#include "protocol.h"
#include "sync_math.h"
#include "clock_discipline.h"
#include "chain_time.h"
#include "envelope_transport.h"
#include "audio_integration.h"
#include "airtime_budget.h"
#ifndef AUDIO_CAPTURE_C6
#define AUDIO_CAPTURE_C6 0
#endif
#ifndef AUDIO_THRESHOLD
#define AUDIO_THRESHOLD 70
#endif
#include "audio_capture_c6.h"
// ML_DETECTOR=1: chainsaw classifier (TFLite Micro) decides when to send an envelope,
// instead of the AUDIO_THRESHOLD sound level. See README_ML_LORA.md.
#ifndef ML_DETECTOR
#define ML_DETECTOR 0
#endif
#include "ml/ml_audio_c6.h"
#ifndef WIFI_UPLINK
#define WIFI_UPLINK 0
#endif
#if WIFI_UPLINK && NODE_ID == 0
#include "wifi_uplink.h"
WifiUplink uplink;
#endif

#ifndef NODE_ID
#error "Set NODE_ID=0 (root), 1..LAST_NODE_ID (sensors)"
#endif
// Static chain 0 <- 1 <- ... <- LAST_NODE_ID; the last node is the leaf.
#ifndef LAST_NODE_ID
#define LAST_NODE_ID 2
#endif
#ifndef DEMO_ENVELOPE
#define DEMO_ENVELOPE 0
#endif
static_assert(LAST_NODE_ID >= 1 && LAST_NODE_ID <= MAX_NODE_ID, "LAST_NODE_ID must be 1..MAX_NODE_ID");
static_assert(NODE_ID >= 0 && NODE_ID <= LAST_NODE_ID, "NODE_ID must be 0..LAST_NODE_ID");
static constexpr int PARENT_ID = NODE_ID == 0 ? -1 : NODE_ID - 1;
static constexpr int CHILD_ID = NODE_ID < LAST_NODE_ID ? NODE_ID + 1 : -1;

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
volatile std::int64_t irqAtUs = 0;
void IRAM_ATTR onDio1() {
  irqAtUs = esp_timer_get_time();
  irqPending = true;
}

enum RadioState : std::uint8_t { RADIO_IDLE, RADIO_RX, RADIO_TX };
enum TxPurpose : std::uint8_t { TX_NONE, TX_REQUEST, TX_REPLY, TX_FOLLOWUP, TX_AUDIO, TX_ACK };
RadioState radioState = RADIO_IDLE;
TxPurpose txPurpose = TX_NONE;
std::int64_t txStartedUs = 0;
static constexpr std::int64_t TURNAROUND_US = 40000LL;
static constexpr std::int64_t SYNC_PERIOD_US = 60000000LL;
static constexpr std::int64_t EXCHANGE_TIMEOUT_US = 3000000LL;
static constexpr std::int64_t TX_TIMEOUT_US = 1500000LL;
static constexpr std::int64_t AUDIO_GAP_US = 50000LL;
static constexpr std::int64_t AUDIO_ACK_TIMEOUT_US = 4000000LL;
static constexpr std::uint8_t AUDIO_MAX_ATTEMPTS = 3;
static constexpr std::uint8_t EVENT_QUEUE_CAP = 4;
static constexpr std::uint8_t ACK_QUEUE_CAP = 4;

ClockDiscipline upstreamModel; // NODE 1 local -> root; NODE 2 local -> relay.
std::uint16_t nextSyncSeq = 0;
std::int64_t nextSyncDueUs = 3000000LL + NODE_ID * 9000000LL;
std::int64_t lastCorrectionUs = 0;
std::uint32_t gatewayBootId = 0;
AirtimeBudget airtimeBudget;
std::int64_t lastDutyWarningUs = -100000000LL;

struct ClientExchange {
  std::uint16_t seq = 0;
  std::int64_t startedUs = 0, t1 = 0, t2 = 0, t4 = 0;
  bool gotReply = false;
} client;
struct ServerExchange {
  bool replyQueued = false, followupQueued = false;
  std::uint8_t child = 0;
  std::uint16_t seq = 0;
  std::int64_t t2 = 0, t3 = 0, replyDueUs = 0, followupDueUs = 0;
} server;

EnvelopeEvent eventQueue[EVENT_QUEUE_CAP]{};
std::uint8_t eventHead = 0, eventCount = 0;
struct AudioSender {
  bool active = false, awaitingAck = false;
  std::uint8_t stage = 0, attempts = 0;
  std::int64_t dueUs = 0;
  EnvelopeEvent event{};
} audioSender;
AudioAckFrame ackQueue[ACK_QUEUE_CAP]{};
std::uint8_t ackHead = 0, ackCount = 0;
std::int64_t ackNextDueUs = 0;
EnvelopeAssembler assemblers[MAX_NODE_ID + 1];
#if AUDIO_CAPTURE_C6 && defined(HW_XIAO_C6)
#if ML_DETECTOR
MlAudioC6 audioCapture;
// One detected event may wait for clock sync (submitEnvelope refuses while unsynced);
// its first-sample timestamp stays valid, so it is retried for a while, not dropped.
MlEvent pendingMlEvent;
bool havePendingMlEvent = false;
std::int64_t pendingMlEventSinceUs = 0;
static constexpr std::int64_t ML_EVENT_RETRY_US = 30000000LL;
#else
AudioCaptureC6 audioCapture;
std::int64_t lastAudioProbeUs = -120000000LL;
#endif
std::int64_t lastAdcStatusUs = 0;
#endif

void clearClient() { client = ClientExchange{}; }
bool serverBusy() {
  return server.replyQueued || server.followupQueued ||
         txPurpose == TX_REPLY || txPurpose == TX_FOLLOWUP;
}
void armReceive() {
  digitalWrite(PIN_RF_SWITCH, HIGH);
  noInterrupts(); irqPending = false; interrupts();
  radioState = RADIO_RX;
  const int16_t s = radio.startReceive();
  if (s != RADIOLIB_ERR_NONE) {
    radioState = RADIO_IDLE;
    Serial.printf("RX start error=%d\n", s);
  }
}
bool startSend(const void* data, std::size_t len, TxPurpose purpose) {
  if (radioState != RADIO_RX) return false;
  const std::int64_t now = esp_timer_get_time();
  const std::uint32_t toa = radio.getTimeOnAir(len); // RadioLib returns microseconds.
  // 25% margin for symbol-time rounding and accounting conservatism.
  const std::uint32_t reservedUs = toa + toa / 4;
  if (!airtimeBudget.reserve(now, reservedUs)) {
    if (now - lastDutyWarningUs >= 60000000LL) {
      Serial.printf("DUTY_LIMIT node=%d deferred type=%u bytes=%u\n",
                    NODE_ID, unsigned(purpose), unsigned(len));
      lastDutyWarningUs = now;
    }
    return false;
  }
  const int16_t standbyStatus = radio.standby();
  if (standbyStatus != RADIOLIB_ERR_NONE) {
    Serial.printf("Standby error=%d\n", standbyStatus); return false;
  }
  digitalWrite(PIN_RF_SWITCH, LOW);
  noInterrupts(); irqPending = false; interrupts();
  txPurpose = purpose;
  radioState = RADIO_TX;
  txStartedUs = esp_timer_get_time();
  const int16_t s = radio.startTransmit(reinterpret_cast<std::uint8_t*>(const_cast<void*>(data)), len);
  if (s != RADIOLIB_ERR_NONE) {
    Serial.printf("TX start error=%d purpose=%u\n", s, unsigned(purpose));
    radioState = RADIO_IDLE; txPurpose = TX_NONE; armReceive(); return false;
  }
  return true;
}

template<typename T>
bool startSend(const T& value, TxPurpose purpose) {
  return startSend(&value, sizeof(T), purpose);
}

bool enqueueEvent(const EnvelopeEvent& e) {
  if (!envelopeValid(e) || eventCount == EVENT_QUEUE_CAP) return false;
  const std::uint8_t tail = (eventHead + eventCount) % EVENT_QUEUE_CAP;
  eventQueue[tail] = e;
  ++eventCount;
  return true;
}
void enqueueAck(std::uint8_t receiver, std::uint8_t origin, std::uint32_t id) {
  if (!ackCount) ackNextDueUs = esp_timer_get_time() + TURNAROUND_US;
  if (ackCount == ACK_QUEUE_CAP) {
    Serial.println("ACK_QUEUE_FULL"); return;
  }
  const std::uint8_t tail = (ackHead + ackCount) % ACK_QUEUE_CAP;
  ackQueue[tail] = makeAudioAck(NODE_ID, receiver, origin, id);
  ++ackCount;
}

// Root serial protocol: one complete JSON line per verified envelope.
// Timestamp is root *uptime*; Python gateway bridge maps it to Unix epoch.
#if NODE_ID == 0
void printEnvelopeForBridge(const EnvelopeEvent& e) {
  const std::int64_t now = esp_timer_get_time();
  // Built in one buffer and written at once, so a log line from another task
  // cannot land in the middle of the JSON.
  static char line[1400];
  int n = snprintf(line, sizeof line, "ENVELOPE_JSON {\"boot_id\":\"%08lx\",\"node_id\":\"node%u\","
                "\"event_id\":%lu,\"root_start_us\":%lld,\"root_now_us\":%lld,"
                "\"sample_rate_hz\":%u,\"sync_age_ms\":%u,\"hops\":%u,"
                "\"demo\":%s,\"envelope\":[",
                static_cast<unsigned long>(gatewayBootId), unsigned(e.origin),
                static_cast<unsigned long>(e.event_id),
                static_cast<long long>(e.start_parent_us), static_cast<long long>(now),
                unsigned(e.rate_hz), unsigned(e.sync_age_ms), unsigned(e.hops),
                (e.flags & AUDIO_FLAG_DEMO) ? "true" : "false");
  for (std::uint16_t i = 0; i < e.count; ++i)
    n += snprintf(line + n, sizeof line - n, "%s%u", i ? "," : "", unsigned(e.samples[i]));
  snprintf(line + n, sizeof line - n, "]}");
  Serial.println(line);
#if WIFI_UPLINK
  uplink.submit(e);
#endif
}
#endif

// Interface for Mateusz's audio pipeline. Non-blocking: copy into bounded queue.
// Called after complete envelope acquisition, with timestamp of FIRST sample.
bool submitEnvelopeImpl(const std::uint8_t* samples, std::uint16_t count,
                        std::uint16_t rate_hz, std::int64_t first_sample_local_us,
                        bool demo) {
  if (!samples || count == 0 || count > AUDIO_MAX_SAMPLES ||
      rate_hz == 0 || rate_hz > 1000 || first_sample_local_us < 0) return false;
  const std::int64_t now = esp_timer_get_time();
  if (first_sample_local_us > now) return false;
#if NODE_ID != 0
  if (!upstreamModel.fresh(now)) return false;
#endif
  EnvelopeEvent e{};
  e.origin = NODE_ID; e.event_id = esp_random();
  e.flags = demo ? AUDIO_FLAG_DEMO : 0;
  e.rate_hz = rate_hz; e.count = count;
  std::memcpy(e.samples, samples, count);
  e.crc32 = envelopeCrc32(e.samples, count);
#if NODE_ID == 0
  e.start_parent_us = first_sample_local_us;
  printEnvelopeForBridge(e);
  return true;
#else
  e.start_parent_us = upstreamModel.corrected(first_sample_local_us);
  const std::int64_t age_ms = (now - lastCorrectionUs) / 1000;
  e.sync_age_ms = static_cast<std::uint32_t>(age_ms);
  if (!enqueueEvent(e)) return false;
  Serial.printf("AUDIO_ENQUEUED node=%d id=%lu samples=%u parent_us=%lld demo=%d\n",
                NODE_ID, static_cast<unsigned long>(e.event_id), unsigned(e.count),
                static_cast<long long>(e.start_parent_us), demo ? 1 : 0);
  return true;
#endif
}
bool submitEnvelope(const std::uint8_t* samples, std::uint16_t count,
                    std::uint16_t rate_hz, std::int64_t first_sample_local_us) {
  return submitEnvelopeImpl(samples, count, rate_hz, first_sample_local_us, false);
}

void handleSync(const Frame& f, std::int64_t rxAtUs) {
  if (!validFrame(f) || f.dst != NODE_ID) return;
  if (CHILD_ID >= 0 && f.type == SYNC_REQ && f.src == CHILD_ID) {
    if (serverBusy() || (NODE_ID != 0 && client.seq != 0)) {
      Serial.printf("BUSY child=%u seq=%u\n", f.src, f.seq); return;
    }
    server.child = f.src; server.seq = f.seq; server.t2 = rxAtUs;
    server.replyDueUs = esp_timer_get_time() + TURNAROUND_US;
    server.replyQueued = true;
    Serial.printf("SYNC_REQ RX_DONE parent=%d child=%u seq=%u\n", NODE_ID, f.src, f.seq);
    return;
  }
  if (PARENT_ID >= 0 && client.seq != 0 && f.src == PARENT_ID && f.seq == client.seq) {
    if (f.type == SYNC_REPLY && client.t1 != 0) {
      client.t2 = f.t2; client.t4 = rxAtUs; client.gotReply = true;
      Serial.printf("SYNC_REPLY RX_DONE node=%d from=%u seq=%u\n", NODE_ID, f.src, f.seq);
    } else if (f.type == SYNC_FOLLOWUP && client.gotReply && f.t3 > 0) {
      const SyncEstimate m = estimateSync(client.t1, client.t2, f.t3, client.t4);
      const std::int64_t rtt = m.rtt_us;
      if (rtt < -10000 || rtt > 100000) {
        Serial.printf("REJECT node=%d seq=%u rtt_est=%lld us\n", NODE_ID, f.seq,
                      static_cast<long long>(rtt));
      } else if (upstreamModel.add(client.t4, m.offset_us, rtt < 0 ? 0 : rtt)) {
        lastCorrectionUs = client.t4;
        Serial.printf("SYNC_CHAIN stratum=%d parent=%d seq=%u offset=%lld us "
                      "drift=%.2f ppm rtt_est=%lld us samples=%u (UNCALIBRATED)\n",
                      NODE_ID, PARENT_ID, f.seq,
                      static_cast<long long>(upstreamModel.offsetAt(client.t4)),
                      upstreamModel.offsetSlopePpm(), static_cast<long long>(rtt),
                      unsigned(upstreamModel.sampleCount()));
      }
      clearClient();
    }
  }
}

// Only expected direct neighbor is accepted; src denotes the transmitter,
// while origin identifies the microphone that acquired the envelope.
bool validIncomingAudio(std::uint8_t sender, std::uint8_t origin) {
  // From our child only, carrying an envelope recorded by it or further down the chain.
  return CHILD_ID >= 0 && sender == CHILD_ID && origin >= CHILD_ID && origin <= LAST_NODE_ID;
}
void handleAudioMeta(const AudioMetaFrame& m) {
  if (!validHeader(m.h) || m.h.dst != NODE_ID ||
      !validIncomingAudio(m.h.src, m.origin)) return;
  const EnvelopeReceive s = assemblers[m.origin].onMeta(m);
  if (s == EnvelopeReceive::ALREADY_DELIVERED) {
    Serial.printf("AUDIO_DUP_META origin=%u id=%lu (waiting for replayed chunks)\n",
                  m.origin, static_cast<unsigned long>(m.event_id));
  } else if (s == EnvelopeReceive::ACCEPTED) {
    Serial.printf("AUDIO_META_RX via=%u origin=%u id=%lu n=%u\n",
                  m.h.src, m.origin, static_cast<unsigned long>(m.event_id), m.sample_count);
  } else {
    Serial.println("AUDIO_META_INVALID");
  }
}
void handleAudioChunk(const AudioChunkFrame& c) {
  if (!validHeader(c.h) || c.h.dst != NODE_ID ||
      !validIncomingAudio(c.h.src, c.origin)) return;
  EnvelopeAssembler& a = assemblers[c.origin];
  const EnvelopeReceive status = a.onChunk(c);
  if (status == EnvelopeReceive::ALREADY_DELIVERED) {
    enqueueAck(c.h.src, c.origin, c.event_id);
    Serial.printf("AUDIO_REACK origin=%u id=%lu\n", c.origin,
                  static_cast<unsigned long>(c.event_id));
    return;
  }
  if (status == EnvelopeReceive::CRC_ERROR) {
    Serial.printf("AUDIO_CRC_FAIL origin=%u id=%lu\n", c.origin,
                  static_cast<unsigned long>(c.event_id)); return;
  }
  if (status != EnvelopeReceive::COMPLETE) return;
#if NODE_ID == 0
  EnvelopeEvent e = a.event();
  printEnvelopeForBridge(e);
  Serial.printf("AUDIO_COMPLETE origin=%u via=%u hops=%u id=%lu\n", e.origin,
                c.h.src, e.hops, static_cast<unsigned long>(e.event_id));
  a.markDelivered();
  enqueueAck(c.h.src, e.origin, e.event_id);
#else  // relay: child's time is in our clock, convert one hop up
  EnvelopeEvent e = a.event();
  const std::int64_t now = esp_timer_get_time();
  if (!upstreamModel.fresh(now)) {
    Serial.println("AUDIO_DROP relay_upstream_unsynced"); return;
  }
  e.start_parent_us = relayToRootTime(upstreamModel, e.start_parent_us);
  e.hops++;
  const std::int64_t age_ms = (now - lastCorrectionUs) / 1000;
  const std::uint32_t relayAge = static_cast<std::uint32_t>(age_ms);
  if (relayAge > e.sync_age_ms) e.sync_age_ms = relayAge;
  if (!enqueueEvent(e)) {
    Serial.println("AUDIO_DROP relay_queue_full retry_expected"); return;
  }
  a.markDelivered();
  enqueueAck(c.h.src, e.origin, e.event_id);
  Serial.printf("AUDIO_RELAY_QUEUED origin=%u id=%lu root_us=%lld\n", e.origin,
                static_cast<unsigned long>(e.event_id),
                static_cast<long long>(e.start_parent_us));
#endif
}
void handleAudioAck(const AudioAckFrame& a) {
#if NODE_ID != 0
  if (!validHeader(a.h) || a.h.type != AUDIO_ACK ||
      a.h.dst != NODE_ID || a.h.src != PARENT_ID || !audioSender.active ||
      !audioSender.awaitingAck || a.code != 0 ||
      a.origin != audioSender.event.origin ||
      a.event_id != audioSender.event.event_id) return;
  Serial.printf("AUDIO_ACK_RX node=%d origin=%u id=%lu attempt=%u\n",
                NODE_ID, a.origin, static_cast<unsigned long>(a.event_id),
                unsigned(audioSender.attempts));
  audioSender = AudioSender{};
#else
  (void)a;
#endif
}

void onTxDone(TxPurpose purpose, std::int64_t atUs) {
  if (purpose == TX_REQUEST) {
    client.t1 = atUs;
    Serial.printf("SYNC_REQ TX_DONE node=%d parent=%d seq=%u\n", NODE_ID, PARENT_ID, client.seq);
  } else if (purpose == TX_REPLY) {
    server.t3 = atUs; server.followupDueUs = atUs + TURNAROUND_US;
    server.followupQueued = true;
  } else if (purpose == TX_FOLLOWUP) {
    Serial.printf("SYNC_FOLLOWUP TX_DONE parent=%d child=%u seq=%u\n",
                  NODE_ID, server.child, server.seq);
    server.child = 0;
  } else if (purpose == TX_AUDIO && audioSender.active) {
    ++audioSender.stage;
    if (audioSender.stage > audioChunkCount(audioSender.event.count)) {
      audioSender.awaitingAck = true;
      audioSender.dueUs = atUs + AUDIO_ACK_TIMEOUT_US;
      Serial.printf("AUDIO_WAIT_ACK node=%d origin=%u id=%lu\n", NODE_ID,
                    audioSender.event.origin, static_cast<unsigned long>(audioSender.event.event_id));
    } else {
      audioSender.dueUs = atUs + AUDIO_GAP_US;
    }
  }
}
void pollRadio() {
  if (!irqPending) return;
  noInterrupts();
  const std::int64_t atUs = irqAtUs;
  irqPending = false;
  interrupts();
  if (radioState == RADIO_TX) {
    const TxPurpose purpose = txPurpose;
    const int16_t s = radio.finishTransmit();
    radioState = RADIO_IDLE; txPurpose = TX_NONE;
    if (s == RADIOLIB_ERR_NONE) onTxDone(purpose, atUs);
    else Serial.printf("TX finish error=%d purpose=%u\n", s, unsigned(purpose));
    armReceive();
  } else if (radioState == RADIO_RX) {
    std::uint8_t raw[sizeof(AudioChunkFrame)]{};
    const std::size_t len = radio.getPacketLength();
    const int16_t status = (len >= sizeof(WireHeader) && len <= sizeof(raw)) ?
      radio.readData(raw, len) : -999;
    radioState = RADIO_IDLE;
    if (status == RADIOLIB_ERR_NONE) {
      WireHeader h{};
      std::memcpy(&h, raw, sizeof(h));
      if (validHeader(h)) {
        if (h.type <= FORWARDED_EVENT && len == sizeof(Frame)) {
          Frame f{}; std::memcpy(&f, raw, len); handleSync(f, atUs);
        } else if (h.type == AUDIO_META && len == sizeof(AudioMetaFrame)) {
          AudioMetaFrame f{}; std::memcpy(&f, raw, len); handleAudioMeta(f);
        } else if (h.type == AUDIO_CHUNK && len == sizeof(AudioChunkFrame)) {
          AudioChunkFrame f{}; std::memcpy(&f, raw, len); handleAudioChunk(f);
        } else if (h.type == AUDIO_ACK && len == sizeof(AudioAckFrame)) {
          AudioAckFrame f{}; std::memcpy(&f, raw, len); handleAudioAck(f);
        }
      }
    } else {
      Serial.printf("RX invalid len=%u status=%d\n", unsigned(len), status);
    }
    armReceive();
  }
}

#if DEMO_ENVELOPE
std::int64_t nextDemoDueUs = 90000000LL + NODE_ID * 7000000LL;
void maybeSubmitDemo(std::int64_t now) {
  if (now < nextDemoDueUs) return;
  nextDemoDueUs = now + 120000000LL;
  std::uint8_t samples[AUDIO_MAX_SAMPLES]{};
  for (unsigned i = 0; i < AUDIO_MAX_SAMPLES; ++i) {
    // Distinctive test shape; not a measured acoustic event and not for TDOA.
    const int delta = i > 70 ? int(i) - 70 : 70 - int(i);
    samples[i] = static_cast<std::uint8_t>(delta < 35 ? 220 - 5 * delta : 8);
  }
  if (!submitEnvelopeImpl(samples, AUDIO_MAX_SAMPLES, 100, now - 2000000LL, true))
    Serial.printf("DEMO_ENVELOPE_SKIPPED node=%d unsynced_or_queue_full\n", NODE_ID);
}
#endif

void setup() {
  // USB serial: with a host attached but nobody reading the port, the default
  // 100 ms timeout made every print block ~2 s, which broke LoRa sync. A 2 kB buffer
  // holds a full ENVELOPE_JSON line; a 1 ms timeout drops logs instead of blocking.
  Serial.setTxBufferSize(2048);
  Serial.begin(115200);
  Serial.setTxTimeoutMs(1);
  delay(1200);
  gatewayBootId = esp_random();
  Serial.printf("NODE_ID=%d stratum=%d parent=%d child=%d LoRa v4 demo=%d\n",
                NODE_ID, NODE_ID, PARENT_ID, CHILD_ID, DEMO_ENVELOPE);
#if NODE_ID == 0
  Serial.printf("GW_BOOT boot_id=%08lx root_us=%lld\n",
                static_cast<unsigned long>(gatewayBootId),
                static_cast<long long>(esp_timer_get_time()));
#endif
#if AUDIO_CAPTURE_C6 && defined(HW_XIAO_C6) && ML_DETECTOR
  // Detector tasks run on their own: start them before the radio, so a board without
  // (or with a failing) SX1262 still shows ML_WIN logs for bench tests of the detector.
  if (!audioCapture.begin()) Serial.println("ADC_DISABLED: initialization failed");
#endif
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
  Serial.println("Radio ready v4");
#if WIFI_UPLINK && NODE_ID == 0
  uplink.begin();
#endif
#if AUDIO_CAPTURE_C6 && defined(HW_XIAO_C6) && !ML_DETECTOR
  if (!audioCapture.begin()) Serial.println("ADC_DISABLED: initialization failed");
#endif
}

void loop() {
  pollRadio();
#if WIFI_UPLINK && NODE_ID == 0
  uplink.poll();
#endif
  const std::int64_t now = esp_timer_get_time();
#if AUDIO_CAPTURE_C6 && defined(HW_XIAO_C6)
#if ML_DETECTOR
  // Chainsaw detected (2 of 3 windows, cooldown): envelope of the voting 2 s,
  // timestamped at its first acquired sample.
  if (!havePendingMlEvent && audioCapture.pop(pendingMlEvent)) {
    havePendingMlEvent = true;
    pendingMlEventSinceUs = now;
    Serial.printf("ML_EVENT node=%d p_max=%.3f first_us=%lld\n", NODE_ID,
                  double(pendingMlEvent.p_max),
                  (long long)pendingMlEvent.envelope.first_sample_local_us);
  }
  if (havePendingMlEvent) {
    const CapturedEnvelope& env = pendingMlEvent.envelope;
    if (submitEnvelope(env.values, CapturedEnvelope::kCount, CapturedEnvelope::kRateHz,
                       env.first_sample_local_us)) {
      havePendingMlEvent = false;
      Serial.printf("ML_EVENT_SUBMITTED node=%d first_us=%lld\n", NODE_ID,
                    (long long)env.first_sample_local_us);
    } else if (now - pendingMlEventSinceUs > ML_EVENT_RETRY_US) {
      havePendingMlEvent = false;
      Serial.printf("ML_EVENT_DROPPED node=%d unsynced_or_queue_full for %llds\n", NODE_ID,
                    (long long)(ML_EVENT_RETRY_US / 1000000LL));
    }
  }
  if (now - lastAdcStatusUs > 30000000LL) {
    lastAdcStatusUs = now;
    Serial.printf("ADC_DIAG node=%d battery_adc_raw=%u dropped_windows=%lu ml_last_p=%.3f "
                  "ml_envelopes_lost=%lu adc_clock_ppm=%ld\n",
                  NODE_ID, unsigned(audioCapture.batteryRaw()),
                  (unsigned long)audioCapture.droppedWindows(), double(audioCapture.lastP()),
                  (unsigned long)audioCapture.expiredEnvelopes(), audioCapture.adcClockPpm());
  }
#else
  // Acoustic transport validation: trigger by sound level, NOT TFLite classification.
  // The actual chainsaw classifier will replace this threshold trigger.
  CapturedEnvelope acquired;
  if (audioCapture.pop(acquired)) {
    uint8_t peak = 0;
    for (uint8_t v : acquired.values) if (v > peak) peak = v;
    if (peak >= AUDIO_THRESHOLD && now - lastAudioProbeUs >= 90000000LL) {
      if (submitEnvelope(acquired.values, CapturedEnvelope::kCount,
                         CapturedEnvelope::kRateHz, acquired.first_sample_local_us)) {
        lastAudioProbeUs = now;
        Serial.printf("ADC_AUDIO_PROBE node=%d peak=%u first_us=%lld (NOT_ML)\n",
                      NODE_ID, unsigned(peak), (long long)acquired.first_sample_local_us);
      } else {
        Serial.printf("ADC_AUDIO_WAIT node=%d peak=%u unsynced_or_queue_full\n",
                      NODE_ID, unsigned(peak));
      }
    }
  }
  if (now - lastAdcStatusUs > 30000000LL) {
    lastAdcStatusUs = now;
    Serial.printf("ADC_DIAG node=%d battery_adc_raw=%u dropped_windows=%lu\n",
                  NODE_ID, unsigned(audioCapture.batteryRaw()),
                  (unsigned long)audioCapture.droppedWindows());
  }
#endif  // ML_DETECTOR
#endif
  if (radioState == RADIO_TX && now - txStartedUs > TX_TIMEOUT_US) {
    Serial.printf("TX timeout purpose=%u\n", unsigned(txPurpose));
    radio.standby(); radioState = RADIO_IDLE; txPurpose = TX_NONE;
    // Retry stalled audio from its metadata, never silently skip a chunk.
    if (audioSender.active && !audioSender.awaitingAck) {
      audioSender.stage = 0;
      audioSender.dueUs = now + AUDIO_GAP_US;
    }
    armReceive();
  }
  // Priority 1: complete child sync exchange before other TX.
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
  // Priority 2: acknowledge verified envelope (small reply, 40 ms turnaround).
  if (ackCount && !serverBusy() && radioState == RADIO_RX && now >= ackNextDueUs &&
      (NODE_ID == 0 || client.seq == 0)) {
    if (startSend(ackQueue[ackHead], TX_ACK)) {
      ackHead = (ackHead + 1) % ACK_QUEUE_CAP;
      --ackCount;
      ackNextDueUs = now + TURNAROUND_US;
    }
  }
#if NODE_ID != 0
  if (client.seq != 0 && now - client.startedUs > EXCHANGE_TIMEOUT_US) {
    Serial.printf("SYNC timeout node=%d seq=%u\n", NODE_ID, client.seq);
    clearClient();
  }
  // Priority 3: periodic discipline against parent.
  if (now >= nextSyncDueUs && client.seq == 0 && !serverBusy() &&
      radioState == RADIO_RX && !audioSender.active && ackCount == 0) {
    nextSyncDueUs = now + SYNC_PERIOD_US;
    client.seq = ++nextSyncSeq;
    client.startedUs = now;
    Frame req = makeFrame(SYNC_REQ, NODE_ID, PARENT_ID, client.seq);
    if (!startSend(req, TX_REQUEST)) clearClient();
  }
  // Priority 4: stop-and-wait ARQ, entire event retried up to 3 attempts.
  if (audioSender.active && audioSender.awaitingAck && now >= audioSender.dueUs) {
    if (audioSender.attempts >= AUDIO_MAX_ATTEMPTS) {
      Serial.printf("AUDIO_FAILED origin=%u id=%lu after=%u attempts\n",
                    audioSender.event.origin,
                    static_cast<unsigned long>(audioSender.event.event_id),
                    unsigned(audioSender.attempts));
      audioSender = AudioSender{};
    } else {
      audioSender.awaitingAck = false;
      audioSender.stage = 0;
      audioSender.dueUs = now + AUDIO_GAP_US;
      Serial.printf("AUDIO_RETRY origin=%u id=%lu next_attempt=%u\n",
                    audioSender.event.origin,
                    static_cast<unsigned long>(audioSender.event.event_id),
                    unsigned(audioSender.attempts + 1));
    }
  }
  if (!audioSender.active && eventCount) {
    audioSender = AudioSender{};
    audioSender.active = true;
    audioSender.event = eventQueue[eventHead];
    audioSender.dueUs = now;
    eventHead = (eventHead + 1) % EVENT_QUEUE_CAP;
    --eventCount;
  }
  if (audioSender.active && !audioSender.awaitingAck &&
      client.seq == 0 && !serverBusy() && ackCount == 0 &&
      now >= audioSender.dueUs && radioState == RADIO_RX) {
    bool sent = false;
    if (audioSender.stage == 0) {
      const AudioMetaFrame m = makeAudioMeta(audioSender.event, NODE_ID, PARENT_ID);
      sent = startSend(m, TX_AUDIO);
      if (sent) ++audioSender.attempts;
    } else {
      const AudioChunkFrame c = makeAudioChunk(audioSender.event, NODE_ID, PARENT_ID,
                                              audioSender.stage - 1);
      sent = startSend(c, TX_AUDIO);
    }
    if (!sent) audioSender.dueUs = now + AUDIO_GAP_US;
  }
#endif
#if DEMO_ENVELOPE
  maybeSubmitDemo(now);
#endif
  delay(1);
}

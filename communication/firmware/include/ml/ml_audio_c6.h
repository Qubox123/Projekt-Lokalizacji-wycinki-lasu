#pragma once
// ESP32-C6 audio front end with the chainsaw detector (ML_DETECTOR=1).
// Replaces AudioCaptureC6's sound-level trigger; the LoRa loop only pops ready events.
//
//   ADC1 DMA 64 kHz: GPIO0 mic / GPIO5 battery alternating -> 32 kHz each
//   capture task (prio 5): mic 32 kHz -> half-band FIR -> 16 kHz PCM16
//       -> EnvelopeRing (100 Hz, last 4 s)      -> envelopes for submitEnvelope()
//       -> 0.5 s blocks -> queue                -> inference task
//   inference task (prio 1, same as Arduino loop): AudioFeatures (1 s window, 0.5 s hop)
//       -> TFLite Micro v2 -> p -> 2 of 3 + cooldown -> envelope request -> capture task
//
// Why 32 kHz + FIR: the model was trained on audio resampled with
// scipy.signal.resample_poly; plain 16 kHz ADC sampling (no anti-alias filter) and the
// earlier 7 kHz FIR both change the 7-8 kHz band, and p in silence rose from ~0.1 to
// 0.3-0.8 on this microphone (chainsaw_adc_firmware r3 analysis).
//
// Timestamps follow AudioCaptureC6: estimated from DMA read completion and the nominal
// rate, NOT calibrated. They now also account for the FIR group delay (20 samples).
#if defined(HW_XIAO_C6) && AUDIO_CAPTURE_C6 && defined(ML_DETECTOR) && ML_DETECTOR
#include <Arduino.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_adc/adc_continuous.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include "ml/adc_decimator.h"
#include "ml/audio_dsp.h"
#include "ml/chainsaw_model.h"
#include "ml/envelope_ring.h"
#include "ml/event_policy.h"

#ifndef ML_LOG_WINDOWS
#define ML_LOG_WINDOWS 1   // one "ML_WIN" line per 0.5 s; set 0 for quiet field runs
#endif

struct MlEvent {
  CapturedEnvelope envelope;  // 200 x uint8 @ 100 Hz, first_sample_local_us
  float p_max = 0;            // highest p of the three voting windows
};

class MlAudioC6 {
 public:
  static constexpr int kMicHz = 32000;
  static constexpr int kAdcHz = 2 * kMicHz;  // mic + battery interleaved

  bool begin() {
    if (!model_.begin()) {
      Serial.println("ML_DISABLED: model init failed (LoRa keeps running)");
      return false;
    }
    blocks_ = xQueueCreate(2, sizeof(PcmBlock));
    requests_ = xQueueCreate(2, sizeof(Request));
    events_ = xQueueCreate(2, sizeof(MlEvent));
    if (!blocks_ || !requests_ || !events_) { Serial.println("ML_QUEUE_ERROR"); return false; }
    adc_continuous_handle_cfg_t hc{};
    hc.max_store_buf_size = 8192;
    hc.conv_frame_size = 1024;
    esp_err_t s = adc_continuous_new_handle(&hc, &adc_);
    if (s != ESP_OK) { Serial.printf("ADC_HANDLE_ERROR=%d\n", s); return false; }
    adc_digi_pattern_config_t pattern[2]{};
    pattern[0].atten = ADC_ATTEN_DB_12;
    pattern[0].channel = ADC_CHANNEL_0;
    pattern[0].unit = ADC_UNIT_1;
    pattern[0].bit_width = ADC_BITWIDTH_12;
    pattern[1] = pattern[0];
    pattern[1].channel = ADC_CHANNEL_5;
    adc_continuous_config_t cfg{};
    cfg.sample_freq_hz = kAdcHz;
    cfg.conv_mode = ADC_CONV_SINGLE_UNIT_1;
    cfg.format = ADC_DIGI_OUTPUT_FORMAT_TYPE2;
    cfg.pattern_num = 2;
    cfg.adc_pattern = pattern;
    s = adc_continuous_config(adc_, &cfg);
    adc_continuous_evt_cbs_t cbs{};
    cbs.on_pool_ovf = onPoolOverflow;  // real data loss -> reset the audio stream
    if (s == ESP_OK) s = adc_continuous_register_event_callbacks(adc_, &cbs, this);
    if (s == ESP_OK) s = adc_continuous_start(adc_);
    if (s != ESP_OK) { Serial.printf("ADC_START_ERROR=%d\n", s); return false; }
    if (xTaskCreate(captureEntry, "ml_capture", 4096, this, 5, nullptr) != pdPASS ||
        xTaskCreate(inferEntry, "ml_infer", 8192, this, 1, nullptr) != pdPASS) {
      Serial.println("ML_TASK_ERROR"); return false;
    }
    Serial.printf("ML_READY model=out_unified_v2 threshold=%.2f K/N=2/3 cooldown=%ds "
                  "arena_used=%u free_heap=%u\n",
                  double(policy_.threshold()), ML_EVENT_COOLDOWN_S, model_.arenaUsed(),
                  unsigned(esp_get_free_heap_size()));
    Serial.println("ADC_READY GPIO0=mic 32kHz->FIR->16kHz GPIO5=battery");
    Serial.println("ADC_TIMESTAMP_ESTIMATED (DMA read timing; NOT CALIBRATED)");
    return true;
  }

  bool pop(MlEvent& out) { return events_ && xQueueReceive(events_, &out, 0) == pdTRUE; }
  std::uint16_t batteryRaw() const { return last_battery_raw_; }  // not calibrated in mV
  std::uint32_t droppedWindows() const { return gaps_ + dropped_blocks_; }
  std::uint32_t expiredEnvelopes() const { return expired_; }
  float lastP() const { return last_p_; }
  // Measured ADC clock offset vs esp_timer, in ppm (diagnostic; ~+1700 seen on the C6).
  long adcClockPpm() const { return clock_ppm_; }

 private:
  struct PcmBlock {
    std::int16_t pcm[CS_STREAM_HOP];
    std::int64_t first_us;      // acquisition time of pcm[0]
    std::uint32_t seq, epoch;   // continuity: any jump resets the detector state
  };
  struct Request { std::int64_t start_us; float p_max; };

  static bool IRAM_ATTR onPoolOverflow(adc_continuous_handle_t, const adc_continuous_evt_data_t*,
                                       void* self) {
    static_cast<MlAudioC6*>(self)->overflows_ = static_cast<MlAudioC6*>(self)->overflows_ + 1;
    return false;
  }
  static void captureEntry(void* a) { static_cast<MlAudioC6*>(a)->captureLoop(); }
  static void inferEntry(void* a) { static_cast<MlAudioC6*>(a)->inferLoop(); }

  // Acquisition time of the k-th 16 kHz output sample since `anchor`: output k is
  // produced after input 2k+1 and the symmetric FIR delays the signal by HALF inputs.
  static std::int64_t pcmTime(std::int64_t anchor_us, std::uint64_t k) {
    return anchor_us + (std::int64_t(2 * k + 1) - Decimator::HALF) * 1000000LL / kMicHz;
  }

  void restartStream(std::int64_t anchor_us) {
    decimator_.reset();
    anchor_us_ = anchor_us;
    stream_start_us_ = anchor_us;
    mic_samples_ = 0;
    pcm_samples_ = 0;
    filled_ = 0;
    ++epoch_;
    ring_.reset(pcmTime(anchor_us, 0));
  }

  void captureLoop() {
    static std::uint8_t bytes[1024];
    std::uint32_t battery_sum = 0, battery_n = 0;
    restartStream(0);
    bool anchored = false;
    std::uint32_t seen_overflows = 0;
    while (true) {
      std::uint32_t n_bytes = 0;
      const esp_err_t st = adc_continuous_read(adc_, bytes, sizeof(bytes), &n_bytes, 30);
      if (st == ESP_ERR_TIMEOUT) continue;
      if (st != ESP_OK || n_bytes == 0) {
        anchored = false; ++gaps_;
        vTaskDelay(pdMS_TO_TICKS(5));
        continue;
      }
      if (overflows_ != seen_overflows) {  // DMA pool overflowed: samples were lost
        seen_overflows = overflows_;
        if (anchored) ++gaps_;
        anchored = false;
      }
      const std::uint32_t n = n_bytes / sizeof(adc_digi_output_data_t);
      const auto* d = reinterpret_cast<const adc_digi_output_data_t*>(bytes);
      std::uint32_t mic_in_frame = 0;
      for (std::uint32_t i = 0; i < n; ++i)
        if (d[i].type2.channel == ADC_CHANNEL_0) ++mic_in_frame;
      if (!mic_in_frame) continue;
      // First mic sample of this frame was acquired before the software read
      // (estimate, as in AudioCaptureC6, now at 32 kHz).
      const std::int64_t first_us =
          esp_timer_get_time() - std::int64_t(mic_in_frame) * 1000000LL / kMicHz;
      const std::int64_t predicted =
          anchor_us_ + std::int64_t(mic_samples_) * 1000000LL / kMicHz;
      const std::int64_t err = first_us - predicted;
      if (!anchored || err > 200000 || err < -200000) {
        // start, lost samples (overflow / read error) or a >200 ms jump: new stream
        if (anchored) ++gaps_;
        restartStream(first_us);
        anchored = true;
      } else {
        // No samples were lost, only the clocks disagree: the ADC runs ~0.2% off its
        // nominal rate (20 ms after 12 s). Track it smoothly in the time base instead of
        // resetting the detector (which the original 20 ms check did every 12 s).
        anchor_us_ += err / 16;
        ring_.retime(pcmTime(anchor_us_, pcm_samples_));
        if (mic_samples_ > std::uint64_t(kMicHz) * 10) {  // after 10 s, for ADC_DIAG
          const std::int64_t nominal_us = std::int64_t(mic_samples_) * 1000000LL / kMicHz;
          clock_ppm_ = long((nominal_us - (first_us - stream_start_us_)) * 1000000LL / nominal_us);
        }
      }
      for (std::uint32_t i = 0; i < n; ++i) {
        const auto& s = d[i].type2;
        if (s.channel == ADC_CHANNEL_5) {
          battery_sum += s.data;
          if (++battery_n == 1024) {
            last_battery_raw_ = std::uint16_t(battery_sum / battery_n);
            battery_sum = 0; battery_n = 0;
          }
          continue;
        }
        if (s.channel != ADC_CHANNEL_0) continue;
        ++mic_samples_;
        std::int16_t pcm;
        bool clipped;
        if (!decimator_.push(std::uint16_t(s.data), pcm, clipped)) continue;
        onPcm(pcm);
      }
    }
  }

  void onPcm(std::int16_t pcm) {
    if (filled_ == 0) {
      block_.first_us = pcmTime(anchor_us_, pcm_samples_);
      block_.epoch = epoch_;
    }
    ++pcm_samples_;
    block_.pcm[filled_++] = pcm;
    if (filled_ == CS_STREAM_HOP) {
      block_.seq = seq_++;
      // Never block capture behind inference: a lost block is a gap for the detector.
      if (xQueueSend(blocks_, &block_, 0) != pdTRUE) ++dropped_blocks_;
      filled_ = 0;
    }
    ring_.push(pcm);
    Request r;
    while (xQueueReceive(requests_, &r, 0) == pdTRUE) { ring_.request(r.start_us); pending_p_ = r.p_max; }
    MlEvent ev;
    switch (ring_.poll(ev.envelope)) {
      case EnvelopeRing::Poll::READY:
        ev.p_max = pending_p_;
        if (xQueueSend(events_, &ev, 0) != pdTRUE) ++expired_;
        break;
      case EnvelopeRing::Poll::EXPIRED: ++expired_; break;
      default: break;
    }
  }

  void inferLoop() {
    static PcmBlock block;
    std::uint32_t expected = 0, epoch = 0;
    bool have = false;
    while (true) {
      if (xQueueReceive(blocks_, &block, portMAX_DELAY) != pdTRUE) continue;
      if (!have || block.seq != expected || block.epoch != epoch) {
        features_.reset();      // gap: new noise profile, no stale votes
        policy_.reset();
      }
      have = true; expected = block.seq + 1; epoch = block.epoch;
      const std::int64_t t0 = esp_timer_get_time();
      if (!features_.push(block.pcm)) continue;  // first 0.5 s after (re)start
      if (!features_.finite()) { features_.reset(); policy_.reset(); continue; }
      features_.quantize(model_.input(), model_.inputScale(), model_.inputZeroPoint());
      const std::int64_t t1 = esp_timer_get_time();
      const float p = model_.invoke();
      const std::int64_t t2 = esp_timer_get_time();
      if (p < 0) { Serial.println("ML_INFER_ERROR"); continue; }
      last_p_ = p;
      features_.update_noise(p);
      const std::int64_t window_end_us = block.first_us + CS_STREAM_HOP * 1000000LL / CS_SAMPLE_RATE;
      const auto r = policy_.onWindow(p, window_end_us);
#if ML_LOG_WINDOWS
      Serial.printf("ML_WIN p=%.3f alarm=%d dsp_ms=%.0f net_ms=%.0f lag_ms=%.0f\n", double(p),
                    int(r.alarm), (t1 - t0) / 1000.0, (t2 - t1) / 1000.0,
                    (esp_timer_get_time() - window_end_us) / 1000.0);
#endif
      if (r.event) {
        const Request req{r.envelope_start_us, r.p_max};
        if (xQueueSend(requests_, &req, 0) != pdTRUE) ++expired_;
      }
      vTaskDelay(1);  // let IDLE run (task watchdog) between windows
    }
  }

  ChainsawModel model_;
  AudioFeatures features_;     // ~75 kB, lives in the global MlAudioC6 object
  ChainsawEventPolicy policy_;
  Decimator decimator_;
  EnvelopeRing ring_;
  PcmBlock block_{};
  adc_continuous_handle_t adc_ = nullptr;
  QueueHandle_t blocks_ = nullptr, requests_ = nullptr, events_ = nullptr;
  std::int64_t anchor_us_ = 0, stream_start_us_ = 0;
  volatile long clock_ppm_ = 0;
  volatile std::uint32_t overflows_ = 0;
  std::uint64_t mic_samples_ = 0, pcm_samples_ = 0;
  std::uint32_t seq_ = 0, epoch_ = 0;
  int filled_ = 0;
  float pending_p_ = 0;
  volatile float last_p_ = -1;
  volatile std::uint16_t last_battery_raw_ = 0;
  volatile std::uint32_t gaps_ = 0, dropped_blocks_ = 0, expired_ = 0;
};
#endif

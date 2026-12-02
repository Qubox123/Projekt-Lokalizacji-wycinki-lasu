#pragma once
// ESP32-C6 acoustic field-probe: one ADC1 in DMA continuous mode.
// GPIO0 (channel 0): analogue microphone 16 ksample/s.
// GPIO5 (channel 5): battery divider, nominal ~16 ksample/s, averaged diagnostically.
// A FreeRTOS task reads DMA frames; the LoRa loop only consumes completed envelopes.
// Acquisition timestamps estimated from DMA-read completion and nominal sample rate;
// DO NOT treat this as calibrated, microsecond-accurate TDOA acquisition.
#if defined(HW_XIAO_C6) && AUDIO_CAPTURE_C6
#include <Arduino.h>
#include <esp_timer.h>
#include <esp_adc/adc_continuous.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <cstring>
#include "envelope_from_adc.h"

class AudioCaptureC6 {
public:
  bool begin() {
    ready_ = xQueueCreate(3, sizeof(CapturedEnvelope));
    if (!ready_) return false;
    adc_continuous_handle_cfg_t hc{};
    hc.max_store_buf_size = 4096;
    hc.conv_frame_size = 512;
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
    cfg.sample_freq_hz = 32000;  // 2 channels interleaved => nominal 16 kHz each
    cfg.conv_mode = ADC_CONV_SINGLE_UNIT_1;
    cfg.format = ADC_DIGI_OUTPUT_FORMAT_TYPE2;
    cfg.pattern_num = 2;
    cfg.adc_pattern = pattern;
    s = adc_continuous_config(adc_, &cfg);
    if (s == ESP_OK) s = adc_continuous_start(adc_);
    if (s != ESP_OK) { Serial.printf("ADC_START_ERROR=%d\n", s); return false; }
    if (xTaskCreate(taskEntry, "adc_audio", 6144, this, 3, nullptr) != pdPASS) {
      Serial.println("ADC_TASK_ERROR"); return false;
    }
    Serial.println("ADC_READY GPIO0=mic GPIO5=battery nominal_mic_hz=16000");
    Serial.println("ADC_TIMESTAMP_ESTIMATED (DMA read timing; NOT CALIBRATED)");
    return true;
  }
  bool pop(CapturedEnvelope &out) { return ready_ && xQueueReceive(ready_, &out, 0) == pdTRUE; }
  uint16_t batteryRaw() const { return last_battery_raw_; } // not calibrated in millivolts
  uint32_t droppedWindows() const { return dropped_windows_; }
private:
  static void taskEntry(void* arg) { static_cast<AudioCaptureC6*>(arg)->run(); }
  void run() {
    uint8_t bytes[512]{};
    EnvelopeFromAdc dsp;
    CapturedEnvelope completed;
    int64_t anchor_us = 0;
    uint64_t mic_samples = 0;
    uint32_t battery_sum = 0;
    uint32_t battery_n = 0;
    while (true) {
      uint32_t count_bytes = 0;
      const esp_err_t status = adc_continuous_read(adc_, bytes, sizeof(bytes), &count_bytes, 30);
      if (status == ESP_ERR_TIMEOUT) continue;
      if (status != ESP_OK || count_bytes == 0) {
        dsp.reset(); mic_samples = 0; anchor_us = 0;
        ++dropped_windows_;
        vTaskDelay(pdMS_TO_TICKS(5));
        continue;
      }
      const uint32_t frame_count = count_bytes / sizeof(adc_digi_output_data_t);
      const auto* samples = reinterpret_cast<const adc_digi_output_data_t*>(bytes);
      uint32_t mic_in_frame = 0;
      for (uint32_t i=0; i<frame_count; ++i)
        if (samples[i].type2.channel == ADC_CHANNEL_0) ++mic_in_frame;
      if (!mic_in_frame) continue;
      const int64_t read_us = esp_timer_get_time();
      // The first sample was acquired earlier than the software read. This
      // timestamp is an approximation, not an actual ADC/DMA IRQ timestamp.
      const int64_t estimated_first_us = read_us - (int64_t(mic_in_frame) * 1000000LL / 16000LL);
      if (!anchor_us) anchor_us = estimated_first_us;
      else {
        const int64_t predicted_us = anchor_us + int64_t(mic_samples) * 1000000LL / 16000LL;
        if (estimated_first_us - predicted_us > 20000 || predicted_us - estimated_first_us > 20000) {
          dsp.reset(); mic_samples = 0;
          anchor_us = estimated_first_us;
          ++dropped_windows_;
        }
      }
      for (uint32_t i=0; i<frame_count; ++i) {
        const auto& d = samples[i].type2;
        if (d.channel == ADC_CHANNEL_0) {
          const int64_t sample_us = anchor_us + int64_t(mic_samples) * 1000000LL / 16000LL;
          ++mic_samples;
          if (dsp.pushSample(d.data, sample_us, completed)) {
            if (xQueueSend(ready_, &completed, 0) != pdTRUE) ++dropped_windows_;
          }
        } else if (d.channel == ADC_CHANNEL_5) {
          battery_sum += d.data;
          if (++battery_n == 1024) {
            last_battery_raw_ = static_cast<uint16_t>(battery_sum / battery_n);
            battery_sum = 0; battery_n = 0;
          }
        }
      }
    }
  }
  adc_continuous_handle_t adc_ = nullptr;
  QueueHandle_t ready_ = nullptr;
  volatile uint16_t last_battery_raw_ = 0;
  volatile uint32_t dropped_windows_ = 0;
};
#endif

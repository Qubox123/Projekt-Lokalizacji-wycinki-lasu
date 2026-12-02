#pragma once
// Minimal ESP-IDF ADC continuous API stand-in (ESP32-C6 TYPE2 result layout).
#include <cstdint>
typedef int esp_err_t;
constexpr esp_err_t ESP_OK = 0, ESP_ERR_TIMEOUT = 0x107;
typedef struct adc_continuous_ctx_t* adc_continuous_handle_t;
enum adc_unit_t { ADC_UNIT_1 = 0 };
enum adc_channel_t { ADC_CHANNEL_0 = 0, ADC_CHANNEL_5 = 5 };
enum adc_atten_t { ADC_ATTEN_DB_12 = 3 };
enum adc_bitwidth_t { ADC_BITWIDTH_12 = 12 };
enum adc_digi_convert_mode_t { ADC_CONV_SINGLE_UNIT_1 = 1 };
enum adc_digi_output_format_t { ADC_DIGI_OUTPUT_FORMAT_TYPE2 = 1 };
struct adc_continuous_handle_cfg_t { std::uint32_t max_store_buf_size, conv_frame_size; };
struct adc_digi_pattern_config_t { std::uint8_t atten, channel, unit, bit_width; };
struct adc_continuous_config_t {
  std::uint32_t pattern_num; adc_digi_pattern_config_t* adc_pattern;
  std::uint32_t sample_freq_hz; adc_digi_convert_mode_t conv_mode;
  adc_digi_output_format_t format;
};
struct adc_digi_output_data_t {
  union { struct { std::uint32_t data:12, reserved12:1, channel:3, unit:1, reserved17_31:15; } type2;
          std::uint32_t val; };
};
struct adc_continuous_evt_data_t { std::uint8_t* conv_frame_buffer; std::uint32_t size; };
typedef bool (*adc_continuous_callback_t)(adc_continuous_handle_t, const adc_continuous_evt_data_t*, void*);
struct adc_continuous_evt_cbs_t { adc_continuous_callback_t on_conv_done, on_pool_ovf; };
inline esp_err_t adc_continuous_register_event_callbacks(adc_continuous_handle_t, const adc_continuous_evt_cbs_t*, void*) { return ESP_OK; }
inline esp_err_t adc_continuous_new_handle(const adc_continuous_handle_cfg_t*, adc_continuous_handle_t*) { return ESP_OK; }
inline esp_err_t adc_continuous_config(adc_continuous_handle_t, const adc_continuous_config_t*) { return ESP_OK; }
inline esp_err_t adc_continuous_start(adc_continuous_handle_t) { return ESP_OK; }
inline esp_err_t adc_continuous_read(adc_continuous_handle_t, std::uint8_t*, std::uint32_t, std::uint32_t*, std::uint32_t) { return ESP_ERR_TIMEOUT; }

#pragma once
#include <cstdint>
// Call from the detection/application task, NOT from an ADC ISR.
// samples: quantized acoustic envelope (0..255), count <= 200, rate <= 1000 Hz.
// first_sample_local_us: esp_timer_get_time() of the FIRST acoustic sample/window.
// This is NOT the time of ML detection or LoRa transmission.
// Return false when unsynchronized (on nodes 1/2), invalid, or queue full.
bool submitEnvelope(const std::uint8_t* samples, std::uint16_t count,
                    std::uint16_t rate_hz, std::int64_t first_sample_local_us);

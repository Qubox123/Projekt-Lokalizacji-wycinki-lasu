#pragma once
#include <cstdint>
// 41-tap half-band lowpass for 32 kHz -> 16 kHz, Kaiser window beta=5, cutoff 8 kHz.
// Identical to scipy.signal.resample_poly(x, 1, 2), which resampled all training data
// (datasets.py). The previous 7 kHz Hamming FIR removed the 7-8 kHz band (-21 dB at 7.5 kHz),
// which the model reads as chainsaw-like: p in silence rose from ~0.12 to ~0.3-0.8.
// Q15, unity DC gain (sum = 32768). Odd taps away from the centre are exactly zero.
static constexpr int ADC_FIR_TAPS=41;
static constexpr int16_t ADC_FIR[ADC_FIR_TAPS]={0,-34,0,82,0,-160,0,280,0,-458,0,722,0,-1125,0,1812,0,-3307,0,10378,16388,10378,0,-3307,0,1812,0,-1125,0,722,0,-458,0,280,0,-160,0,82,0,-34,0};

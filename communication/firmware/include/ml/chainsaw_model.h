#pragma once
#include <cstdint>

// int8 DS-CNN chainsaw classifier (chainsaw_detector/out_unified_v2) on TensorFlow Lite
// Micro. Implementation: src/chainsaw_model_tflm.cpp (only built with ML_DETECTOR=1).
// Not thread-safe: use from the inference task only.
class ChainsawModel {
 public:
  // Allocates the tensor arena and checks that the model's input/output shapes and
  // quantization match include/ml/feature_config.h. Prints the reason and returns false
  // otherwise (the firmware then falls back to "no ML", LoRa keeps working).
  bool begin();
  std::int8_t* input();                 // CS_N_FRAMES x CS_N_MELS int8, model quantization
  float inputScale() const;
  int inputZeroPoint() const;
  // Runs the network on input(); returns p(chainsaw) in [0, 1] or -1 on error.
  float invoke();
  unsigned arenaUsed() const;
};

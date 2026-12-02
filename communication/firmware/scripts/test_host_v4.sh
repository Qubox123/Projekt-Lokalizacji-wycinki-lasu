#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
for src in tests_native/test_*.cpp; do
  out="/tmp/$(basename "$src" .cpp)"
  g++ -std=c++17 -Wall -Wextra -Werror -Iinclude "$src" -o "$out"
  "$out"
done
for node in 0 1 2; do
  g++ -std=c++17 -Wall -Wextra -Werror \
    -DNODE_ID="$node" -DHW_XIAO_C6 -DDEMO_ENVELOPE=1 \
    -Itests_native/arduino_stubs -Iinclude \
    -fsyntax-only src/main.cpp
  printf 'PASS: C++ firmware API mock, NODE_ID=%s\n' "$node"
done
# ML_DETECTOR path (chainsaw classifier -> envelope -> LoRa); FreeRTOS/ADC stubs only,
# TFLite Micro backend (src/chainsaw_model_tflm.cpp) is checked by the real C6 build.
for node in 0 1 2; do
  g++ -std=c++17 -Wall -Wextra -Werror \
    -DNODE_ID="$node" -DHW_XIAO_C6 -DDEMO_ENVELOPE=0 -DAUDIO_CAPTURE_C6=1 -DML_DETECTOR=1 \
    -Itests_native/arduino_stubs -Itests_native/ml_stubs -Iinclude \
    -fsyntax-only src/main.cpp
  printf 'PASS: C++ firmware API mock, ML_DETECTOR=1, NODE_ID=%s\n' "$node"
done

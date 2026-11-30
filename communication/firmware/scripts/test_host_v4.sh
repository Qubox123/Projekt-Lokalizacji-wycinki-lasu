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

#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
if ! grep -q '^\[env:c6_gateway\]' platformio.ini || ! grep -q '^\[env:c6_node1\]' platformio.ini; then
  echo 'Brak c6_gateway lub c6_node1 w platformio.ini. Nic nie zmieniono.' >&2
  exit 1
fi
if grep -q '^\[env:c6_node2\]' platformio.ini; then
  echo 'c6_node2 already configured.'
  exit 0
fi
cat >> platformio.ini <<'INI'

[env:c6_node2]
extends = env:xiao_base
board = seeed_xiao_esp32c6
build_flags = ${env:xiao_base.build_flags} -DNODE_ID=2 -DHW_XIAO_C6
INI
echo 'Added c6_node2 to platformio.ini.'

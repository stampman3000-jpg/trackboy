#!/usr/bin/env bash
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
MPC_VST="${MPC_VST:-/private/tmp/mpcboy-toolchain-current}"
"${CC:-cc}" -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function \
  -I"$here/build" -I"$MPC_VST/wrapper" "$here/probe.c" "$here/trace.c" "$MPC_VST/wrapper/vst2_wrap.c" \
  "$here/test_probe.c" -lpthread -ldl -lm -o "$here/build/test_probe"
"$here/build/test_probe"

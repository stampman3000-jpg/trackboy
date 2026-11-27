#!/usr/bin/env bash
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
if [ -z "${MPC_VST:-}" ]; then
  echo "Set MPC_VST to an Open MPC mpc-vst-plugins checkout." >&2
  exit 1
fi
"${CC:-cc}" -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function \
  -I"$here/build" -I"$MPC_VST/wrapper" "$here/probe.c" "$here/trace.c" "$MPC_VST/wrapper/vst2_wrap.c" \
  "$here/test_probe.c" -lpthread -ldl -lm -o "$here/build/test_probe"
"$here/build/test_probe"

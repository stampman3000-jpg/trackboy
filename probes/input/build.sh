#!/usr/bin/env bash
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
if [ -z "${MPC_VST:-}" ]; then
  echo "Set MPC_VST to an Open MPC mpc-vst-plugins checkout." >&2
  exit 1
fi
mkdir -p "$here/build"
python3 "$here/generate.py"
"${CC:-cc}" -O2 -I"$MPC_VST/tools/vendor/force-shadow/tools" \
  -o "$here/build/shadow_art" "$MPC_VST/tools/shadow_art.c" -lm
python3 "$MPC_VST/tools/gen_vst.py" "$here/vst.json"
docker run --rm --platform linux/arm/v7 -u "$(id -u):$(id -g)" \
  -v "$here:/work" -v "$MPC_VST:/mv:ro" -w /work arm32v7/gcc:11-bullseye \
  gcc -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function \
  -fPIC -shared -fvisibility=hidden -Ibuild -I/mv/wrapper probe.c trace.c /mv/wrapper/vst2_wrap.c \
  -lpthread -ldl -lm -Wl,--no-undefined -o build/trackerboy-input-probe.so
python3 "$MPC_VST/tools/skin_check.py" "$here/build/skin/Stampman3000 - VST - TrackerBoy Input Probe"
python3 "$here/stage.py"

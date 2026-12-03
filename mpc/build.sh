#!/usr/bin/env bash
# Build TrackBoy Grid VST2 plugin(s) and skin without modifying the Open MPC
# checkout. Set ARCH=armv7, ARCH=aarch64, or ARCH=all (default).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
ARCH="${ARCH:-all}"
MPC_VST="${MPC_VST:-$root/../../mpc-vst-plugins}"
if [ ! -f "$MPC_VST/wrapper/vst2_wrap.c" ]; then
  for cand in "/tmp/open-mpc-vst-plugins" "$HOME/projects/mpc-vst-plugins"; do
    if [ -f "$cand/wrapper/vst2_wrap.c" ]; then
      MPC_VST="$cand"
      break
    fi
  done
fi
if [ ! -f "$MPC_VST/wrapper/vst2_wrap.c" ]; then
  echo "Set MPC_VST to an Open MPC mpc-vst-plugins checkout (pinned rev a409770)." >&2
  exit 1
fi
MPC_VST="$(cd "$MPC_VST" && pwd)"
mkdir -p "$here/build"

python3 "$here/generate.py"
"${CC:-cc}" -O2 -I"$MPC_VST/tools/vendor/force-shadow/tools" \
  -o "$here/build/shadow_art" "$MPC_VST/tools/shadow_art.c" -lm
TRACKERBOY_SKIN_FONT_DIR="${TRACKERBOY_SKIN_FONT_DIR:-$MPC_VST/tools/html_art/fonts}" \
  python3 "$MPC_VST/tools/gen_vst.py" "$here/vst.json"
cp "$MPC_VST/wrapper/vst2_wrap.c" "$here/build/vst2_wrap.c"
patch --batch --forward -F 0 "$here/build/vst2_wrap.c" < "$here/vst2-loop.patch"

SRCS="src/tracker.c src/state.c src/tb_ext_noop.c src/midi_devices.c src/mpc_ext_client.c src/native_keys.c src/port_identity.c src/view_state.c src/mpc_adapter.c mpc/build/vst2_wrap.c"

if [ "$ARCH" = "all" ] || [ "$ARCH" = "armv7" ]; then
  echo "=== Building TrackBoy VST2 (armv7 / Gen 1) ==="
  docker run --rm --platform linux/arm/v7 -u "$(id -u):$(id -g)" \
    -v "$root:/work" -v "$MPC_VST:/mv:ro" -w /work arm32v7/gcc:11-bullseye bash -euc "
    gcc -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -fPIC -shared -fvisibility=hidden \
      -Isrc -Impc/build -I/mv/wrapper $SRCS \
      -lpthread -ldl -lm -Wl,--no-undefined -o mpc/build/trackboy-arm32.so
    strip mpc/build/trackboy-arm32.so
    readelf -h mpc/build/trackboy-arm32.so | grep -E 'Class:|Machine:'
    echo \"highest glibc: \$(readelf -V mpc/build/trackboy-arm32.so | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1)\"
    echo \"exports: \$(readelf --dyn-syms -W mpc/build/trackboy-arm32.so | grep -E ' GLOBAL .* [0-9]+ [A-Za-z]' | grep -v UND | awk '{print \$8}' | tr '\n' ' ')\"
  "
  echo "Built: $here/build/trackboy-arm32.so"
fi

if [ "$ARCH" = "all" ] || [ "$ARCH" = "aarch64" ]; then
  echo "=== Building TrackBoy VST2 (aarch64 / Gen 2) ==="
  docker run --rm --platform linux/arm64 -u "$(id -u):$(id -g)" \
    -v "$root:/work" -v "$MPC_VST:/mv:ro" -w /work arm64v8/gcc:12-bookworm bash -euc "
    gcc -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -fPIC -shared -fvisibility=hidden \
      -Isrc -Impc/build -I/mv/wrapper $SRCS \
      -lpthread -ldl -lm -Wl,--no-undefined -o mpc/build/trackboy-arm64.so
    strip mpc/build/trackboy-arm64.so
    readelf -h mpc/build/trackboy-arm64.so | grep -E 'Class:|Machine:'
    echo \"highest glibc: \$(readelf -V mpc/build/trackboy-arm64.so | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1)\"
    echo \"exports: \$(readelf --dyn-syms -W mpc/build/trackboy-arm64.so | grep -E ' GLOBAL .* [0-9]+ [A-Za-z]' | grep -v UND | awk '{print \$8}' | tr '\n' ' ')\"
  "
  echo "Built: $here/build/trackboy-arm64.so"
fi

python3 "$MPC_VST/tools/skin_check.py" "$here/build/skin/Stampman3000 - VST - TrackBoy"

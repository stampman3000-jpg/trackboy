#!/usr/bin/env bash
# Build the prototype without modifying the Open MPC checkout or this repo's
# other plugins. The loop patch applies to the tested Open MPC revision.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
MPC_VST="${MPC_VST:-$root/../../mpc-vst-plugins}"
if [ ! -f "$MPC_VST/wrapper/vst2_wrap.c" ]; then
  echo "Set MPC_VST to an Open MPC mpc-vst-plugins checkout." >&2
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

docker run --rm --platform linux/arm/v7 -u "$(id -u):$(id -g)" \
  -v "$root:/work" -v "$MPC_VST:/mv:ro" -w /work arm32v7/gcc:11-bullseye bash -euc '
  gcc -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -fPIC -shared -fvisibility=hidden \
    -Isrc -Impc/build -I/mv/wrapper src/tracker.c src/state.c src/relationship_rules.c src/relationship_runtime.c src/relationship_math.c src/midi_devices.c src/mpc_ext_client.c src/port_identity.c src/mpc_adapter.c mpc/build/vst2_wrap.c \
    -lpthread -ldl -lm -Wl,--no-undefined -o mpc/build/trackerboy-grid.so
  strip mpc/build/trackerboy-grid.so
  readelf -h mpc/build/trackerboy-grid.so | grep -E "Class:|Machine:"
  echo "highest glibc: $(readelf -V mpc/build/trackerboy-grid.so | grep -o "GLIBC_[0-9.]*" | sort -uV | tail -1)"
  echo "exports: $(readelf --dyn-syms -W mpc/build/trackerboy-grid.so | grep -E " GLOBAL .* [0-9]+ [A-Za-z]" | grep -v UND | awk "{print \$8}" | tr "\n" " ")"
'
python3 "$MPC_VST/tools/skin_check.py" "$here/build/skin/johnny - VST - TrackBoy"
echo "Built: $here/build/trackerboy-grid.so"

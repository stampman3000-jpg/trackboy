#!/usr/bin/env bash
# Build TrackBoy Grid (VST2 + skin) and mpc-clip-bridge (armhf + aarch64),
# then package both into a single user-facing release zip in mpc/build/.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
BRIDGE_DIR="${MPC_CLIP_BRIDGE:-$HOME/projects/mpc-clip-bridge}"

if [ -z "${MPC_VST:-}" ]; then
    for cand in "$root/../../mpc-vst-plugins" "/tmp/open-mpc-vst-plugins" "$HOME/projects/mpc-vst-plugins"; do
        if [ -f "$cand/wrapper/vst2_wrap.c" ]; then
            export MPC_VST="$cand"
            break
        fi
    done
fi

if [ ! -f "$BRIDGE_DIR/build_armhf.sh" ]; then
    echo "Set MPC_CLIP_BRIDGE to your mpc-clip-bridge checkout (tried $BRIDGE_DIR)." >&2
    exit 1
fi

echo "=== 1/4 Building mpc-clip-bridge (armhf) ==="
"$BRIDGE_DIR/build_armhf.sh"

if [ -x "$BRIDGE_DIR/build_aarch64.sh" ]; then
    echo "=== 2/4 Building mpc-clip-bridge (aarch64) ==="
    "$BRIDGE_DIR/build_aarch64.sh"
fi

echo "=== 3/4 Building TrackBoy Grid VST2 + skin ==="
"$here/build.sh"

echo "=== 4/4 Packaging combined release archive ==="
MPC_CLIP_BRIDGE="$BRIDGE_DIR" python3 "$here/stage.py"

echo "=== Zip top-level + clip-bridge contents ==="
python3 - "$here/build/TrackBoy-grid-mpc3.10.1.zip" <<'PY'
import sys, zipfile
with zipfile.ZipFile(sys.argv[1]) as zf:
    names = zf.namelist()
    print(f"Total entries: {len(names)}")
    for n in names:
        if not n.startswith("VST2 Plugins/") or n.endswith(".so") or n.endswith("plugin.json") or n.endswith("tb_bridge_banner.png"):
            print("  " + n)
PY

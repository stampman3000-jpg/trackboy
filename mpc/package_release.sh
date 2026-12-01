#!/usr/bin/env bash
# Build catalogue-standard TrackBoy release zips (armv7 + aarch64) and the
# separate optional clip-bridge zip into dist/.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
VERSION="${VERSION:-1.0.1}"
OUT_DIR="${OUT_DIR:-$root/dist}"
BRIDGE_DIR="${MPC_CLIP_BRIDGE:-$HOME/projects/mpc-clip-bridge-public}"

if [ -z "${MPC_VST:-}" ]; then
    for cand in "$root/../../mpc-vst-plugins" "/tmp/open-mpc-vst-plugins" "$HOME/projects/mpc-vst-plugins"; do
        if [ -f "$cand/wrapper/vst2_wrap.c" ]; then
            export MPC_VST="$cand"
            break
        fi
    done
fi

if [ -z "${OPEN_MPC:-}" ]; then
    for cand in "/tmp/open-mpc-latest" "${MPC_VST:-}" "$HOME/projects/mpc-vst-plugins"; do
        if [ -n "$cand" ] && [ -f "$cand/tools/sdk_release.py" ]; then
            export OPEN_MPC="$cand"
            break
        fi
    done
fi

if [ -z "${OPEN_MPC:-}" ] || [ ! -f "$OPEN_MPC/tools/sdk_release.py" ]; then
    echo "Set OPEN_MPC to a latest open-mpc/mpc-vst-plugins checkout containing tools/sdk_release.py." >&2
    exit 1
fi

if [ ! -f "$BRIDGE_DIR/build_armhf.sh" ] || [ ! -f "$BRIDGE_DIR/build_aarch64.sh" ]; then
    echo "Set MPC_CLIP_BRIDGE to your mpc-clip-bridge checkout (tried $BRIDGE_DIR)." >&2
    exit 1
fi

echo "=== 1/4 Building mpc-clip-bridge (armhf + aarch64) ==="
"$BRIDGE_DIR/build_armhf.sh"
"$BRIDGE_DIR/build_aarch64.sh"

echo "=== 2/4 Building TrackBoy VST2 (armv7 + aarch64) and skin ==="
ARCH=all "$here/build.sh"

echo "=== 3/4 Running skin verification ==="
python3 "$root/tests/test_skin.py"

echo "=== 4/4 Packaging catalogue-standard plugin zips + optional clip-bridge zip ==="
OPEN_MPC="$OPEN_MPC" MPC_CLIP_BRIDGE="$BRIDGE_DIR" \
    python3 "$here/stage.py" --version "$VERSION" -o "$OUT_DIR"

echo "=== Release artifacts in $OUT_DIR ==="
ls -lh "$OUT_DIR/TrackBoy-${VERSION}-mpc-armv7.zip" \
       "$OUT_DIR/TrackBoy-${VERSION}-mpc-aarch64.zip" \
       "$OUT_DIR/clip-bridge-${VERSION}.zip"

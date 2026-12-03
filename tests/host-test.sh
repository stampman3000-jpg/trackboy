#!/usr/bin/env bash
# Run the real VST2 wrapper and adapter against an in-process fake ALSA library.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
MPC_VST="${MPC_VST:-$root/../../mpc-vst-plugins}"
mkdir -p "$root/build" "$root/mpc/build"
python3 "$root/mpc/generate.py"
python3 "$MPC_VST/tools/gen_vst.py" "$root/mpc/vst.json" --params-h
cp "$MPC_VST/wrapper/vst2_wrap.c" "$root/build/vst2_wrap.c"
patch --batch --forward -F 0 "$root/build/vst2_wrap.c" < "$root/mpc/vst2-loop.patch"
if [ "$(uname -s)" = Darwin ]; then
  "${CC:-cc}" -std=c11 -Wall -Wextra -Werror -dynamiclib "$root/tests/fake_alsa.c" -o "$root/build/libasound.so.2"
else
  "${CC:-cc}" -std=c11 -Wall -Wextra -Werror -fPIC -shared "$root/tests/fake_alsa.c" -o "$root/build/libasound.so.2"
fi
"${CC:-cc}" -std=gnu11 -O1 -g -DTB_TEST -Wall -Wextra -Wno-unused-parameter -Wno-unused-function \
  -I"$root/src" -I"$root/mpc/build" -I"$MPC_VST/wrapper" \
  "$root/src/tracker.c" "$root/src/state.c" "$root/src/tb_ext_noop.c" "$root/src/midi_devices.c" "$root/src/mpc_ext_client.c" "$root/src/native_keys.c" "$root/src/port_identity.c" "$root/src/view_state.c" "$root/src/mpc_adapter.c" "$root/build/vst2_wrap.c" "$root/tests/test_host.c" \
  -lm -lpthread -ldl -o "$root/build/test_host"
rm -f "$root/build/test_view_state.conf"
if [ "$(uname -s)" = Darwin ]; then
  TB_VIEW_STATE_PATH="$root/build/test_view_state.conf" TB_MIDI_DEVICES_TEST="$root/tests/fixtures/midi-devices.txt" DYLD_LIBRARY_PATH="$root/build${DYLD_LIBRARY_PATH:+:$DYLD_LIBRARY_PATH}" "$root/build/test_host"
else
  TB_VIEW_STATE_PATH="$root/build/test_view_state.conf" TB_MIDI_DEVICES_TEST="$root/tests/fixtures/midi-devices.txt" LD_LIBRARY_PATH="$root/build${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" "$root/build/test_host"
fi

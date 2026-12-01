# TrackBoy

TrackBoy is a tracker-style sequencer plugin for Akai MPC, running on MPC OS 3.10.1. It is a VST2 instrument built on the [open-mpc plugin SDK](https://github.com/open-mpc/mpc-vst-plugins).

On its own it sequences over MIDI. With the optional `mpc-clip-bridge` addin it can also read and write MPC sequence clips natively, using the MPC's own undo.

## Demo

[![TrackBoy demo](https://img.youtube.com/vi/gORNSxW_34A/hqdefault.jpg)](https://youtu.be/gORNSxW_34A)

## Features

- A tracker-style step grid with step and track popups, copy/paste, and undo/redo
- Dynamic per-project track columns in native mode (up to 32 tracks, shown eight at a time), plus a track page stepper
- Up to four polyphonic voices per step on a track
- Eight pattern slots
- Per-track MIDI destination and channel, scales, swing, and velocity modes
- A Euclid fill tool (pulses, rotate, note, and velocity), with undo
- View persistence across sessions
- Optional native clip editing through `mpc-clip-bridge`
- Automatic MIDI fallback, with a top-bar warning banner when the bridge is not connected

## Release Archives

TrackBoy 1.0.1 has two catalogue-standard plugin zips, one per MPC generation. [Open MPC portable catalog format](https://github.com/open-mpc/mpc-vst-plugins)

| Archive | Target | Notes |
|---|---|---|
| `TrackBoy-1.0.1-mpc-armv7.zip` | Gen 1 MPC (32-bit ARM: One, One+, Live, Live II, X, X SE, Key 37, Key 61) | Standalone VST2 plugin + skin (`VST/trackboy-arm32.so`). Verified on Gen 1 MPC One. |
| `TrackBoy-1.0.1-mpc-aarch64.zip` | Gen 2 MPC (64-bit ARM: One G2, XL, Live III, Key 37 G2) | Standalone VST2 plugin + skin (`VST/trackboy-arm64.so`). Built for Gen 2; untested on hardware. |

The original Akai Force is not supported by `mpc-clip-bridge` (the bridge refuses to arm there); TrackBoy still loads and sequences over MIDI.

## Install

See [INSTALL.md](INSTALL.md) for full scripted and manual instructions. In short:

1. **Install the plugin** matching your MPC generation (`TrackBoy-1.0.1-mpc-armv7.zip` for Gen 1, `TrackBoy-1.0.1-mpc-aarch64.zip` for Gen 2):
   - **Manual (MPC OS 3.10.1+, no SSH required):** unzip and copy `portable/Stampman3000 - VST - TrackBoy/` onto your MPC SD card or SSD inside `VST2 Plugins/`.
   - **Scripted (via SSH):** copy the unpacked `TrackBoy-1.0.1/` folder to `/tmp/` on the MPC and run `sh /tmp/TrackBoy-1.0.1/install.sh`.
2. **Optionally install Clip Bridge** (Developer Mode SSH required). Choose the standalone addin zip for your MPC generation and follow its installer instructions. Back up your projects first. [Clip Bridge install guide](https://github.com/stampman3000-jpg/mpc-clip-bridge#install)

### MIDI fallback

If you skip `clip-bridge`, disable it, or update MPC OS so the bridge safely refuses to arm, TrackBoy runs in MIDI mode and displays an amber top-bar banner:

`BRIDGE NOT FOUND — MIDI FALLBACK MODE (INSTALL CLIP-BRIDGE FOR NATIVE CLIPS)`

The banner disappears automatically when the bridge connects.

### Disable or uninstall the bridge

- **Uninstall:** `ssh -t root@<MPC_IP> "sh /data/mpc-addins/clip-bridge/uninstall.sh"`
- **Disable without uninstalling:** `touch /data/mpc-addins/clip-bridge/disabled && systemctl restart acvs` (or set `MPC_CLIP_BRIDGE_DISABLE=1`).

## Building from source

You will need Docker (`arm32v7/gcc:11-bullseye` and `arm64v8/gcc:12-bookworm`), Python 3 + Pillow, a pinned checkout of [open-mpc/mpc-vst-plugins](https://github.com/open-mpc/mpc-vst-plugins) at commit `a409770a3b61402877ca384c97c40934104be2fe` (`MPC_VST`, for `vst2-loop.patch`), a current `open-mpc/mpc-vst-plugins` `main` checkout (`OPEN_MPC`, for `tools/sdk_release.py` and `tools/catalog_check.py`), and `mpc-clip-bridge` (`MPC_CLIP_BRIDGE`) if building the optional bridge zip.

```sh
# Host unit tests
make test

# Optional: VST2 + fake-ALSA host integration tests
MPC_VST=/path/to/open-mpc-a409770 make host-test

# Cross-compile both armv7 + aarch64 TrackBoy VST2 plugins and skin
MPC_VST=/path/to/open-mpc-a40977 ./mpc/build.sh

# Build all 3 release zips into dist/ and validate with catalog_check.py --catalog
MPC_VST=/path/to/open-mpc-a40977 \
OPEN_MPC=/path/to/open-mpc-main \
MPC_CLIP_BRIDGE=/path/to/mpc-clip-bridge \
  ./mpc/package_release.sh
```

`./mpc/build.sh` copies the Open MPC VST2 wrapper into `mpc/build/` and applies `mpc/vst2-loop.patch` there without modifying the SDK checkout. Pass `ARCH=armv7` or `ARCH=aarch64` to build a single target.

Packaged release archives are written to `dist/`:

- `dist/TrackBoy-1.0.1-mpc-armv7.zip`
- `dist/TrackBoy-1.0.1-mpc-aarch64.zip`
- `dist/clip-bridge-1.0.1.zip` (combined companion archive produced by the source packager. The beta install guide uses Clip Bridge's standalone zips.)

The skin uses Titillium Web from `$MPC_VST/tools/html_art/fonts`, passed through `TRACKERBOY_SKIN_FONT_DIR`.

A small optional Mac helper in `mac_keyboard/` can type into the grid through MPC Remote Screen Viewer. See `mac_keyboard/README.md`.

## Known limitations

- `mpc-clip-bridge` is optional and experimental. Gen 2 (`aarch64`) builds of both the plugin and bridge are untested on hardware, and the original Force is not supported by the bridge.
- A firmware update that changes `/usr/bin/MPC` stops the bridge from arming (GNU Build ID + hook prologue gate) until a matching profile is added; TrackBoy stays in MIDI mode.
- The bridge must be installed separately so it loads when the MPC app starts.
- In native mode, audio tracks and TrackBoy's own host track are skipped.
- After a native pattern switch, MPC Undo can revert live Main clips or track loop lengths. TrackBoy keeps the bank copies of the tracks the switch rewrote. Switch away and back to write the saved pattern to Main again. The Grid's Undo and Redo buttons direct you to MPC Undo in native mode.
- While the MPC is playing, a manual pattern change waits and then switches. It waits for the sequence loop when cycle locators are set, otherwise for the next bar, and it switches immediately if neither is known. Stopping applies a waiting change. Choosing the current pattern again cancels it, and the last choice wins. The UI shows `n > m` and `[Pn>Pm]` while a change is waiting. The switch can still land a little after the loop, and tracks with their own loop lengths may not all restart on step 1.
- Native pattern switches write to Main as the bridge processes each track, one track at a time. MPC Undo can still revert those clips afterwards.
- Loading a project saved before native pattern banks were persisted clears any stale bank and captures the active pattern.
- A MIDI destination can show as OFF if the device is missing or ambiguous. Stop playback when connecting or disconnecting devices.

## Credits

- Built on the [open-mpc/mpc-vst-plugins](https://github.com/open-mpc/mpc-vst-plugins) SDK (MIT licence, © sd88me), including the VST2 wrapper, skin tools, catalog release packager, and Titillium Web fonts (SIL Open Font License).
- The optional `mpc-clip-bridge` addin is a separate companion project following [open-mpc addin conventions](https://github.com/open-mpc/mpc-vst-plugins).
- Parts of this project were written with the help of AI coding tools.

## Licence

TrackBoy is released under the MIT License. See [LICENSE](LICENSE). Third-party components keep their own licences.

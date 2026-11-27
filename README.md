# TrackBoy

TrackBoy is a tracker-style sequencer plugin for Akai MPC, running on MPC OS 3.10.1. It is a VST2 instrument built on the [open-mpc plugin SDK](https://github.com/open-mpc/mpc-vst-plugins).

On its own it sequences over MIDI. With the optional mpc-clip-bridge addin it can also read and write MPC sequence clips natively, using the MPC's own undo.

## Features

- A tracker-style step grid with step and track popups, copy/paste, and undo/redo
- Dynamic per-project track columns in native mode (up to 32 tracks, shown eight at a time), plus a track page stepper
- Up to four polyphonic voices per step on a track
- Eight pattern slots
- Per-track MIDI destination and channel, scales, swing, and velocity modes
- A Euclid fill tool (pulses, rotate, note, and velocity), with undo
- View persistence across sessions
- Optional native clip editing through mpc-clip-bridge
- Automatic MIDI fallback, with a top-bar warning when the bridge is not connected

## Requirements

- An Akai MPC running MPC OS 3.10.1
- Developer Mode (SSH) on the MPC only if you want to install the optional bridge

The current clip-bridge profiles cover MPC OS 3.10.1.12:

- **Gen 1** (32-bit ARM): MPC One, One+, Live, Live II, X, X SE, Key 37, and Key 61. Verified on an MPC One.
- **Gen 2** (64-bit ARM): One G2, XL, Live III, and Key 37 G2. Built, but untested on hardware.

The original Force is not supported. The bridge will not arm there; TrackBoy still loads and uses MIDI.

## Install

The release archive is `TrackBoy-grid-mpc3.10.1.zip` (built with `./mpc/package_release.sh`). It contains `INSTALL.txt`, the VST2 plugin, and both 32-bit and 64-bit builds of the bridge.

### 1. Install the plugin

Copy the folder `VST2 Plugins/Stampman3000 - VST - TrackBoy/` onto your MPC SD card or SSD, inside `VST2 Plugins/`.

### 2. Optionally install mpc-clip-bridge

The bridge is a separate, opt-in `LD_PRELOAD` addin. It is loaded when the MPC app starts, and lets TrackBoy read and write sequence clips natively. The plugin cannot install these hooks itself, because the app is already running by the time the plugin loads.

This is unofficial and experimental. Back up your projects first. It is not affiliated with Akai Professional or inMusic.

Enable Developer Mode SSH, copy the `clip-bridge/` folder to the MPC, and run the installer (it detects `armv7` vs `aarch64`):

```sh
scp -r clip-bridge root@<MPC_IP>:/tmp/clip-bridge
ssh -t root@<MPC_IP> "sh /tmp/clip-bridge/install-bridge.sh"
```

The installer can restart the MPC app for you, and it arranges for the addin to load again after a reboot.

The bridge only arms when the running `/usr/bin/MPC` binary matches a known profile (GNU Build ID and hook prologue bytes). If the firmware does not match, the addin stays inert and TrackBoy uses MIDI.

### MIDI fallback

If you skip the bridge, disable it, or it refuses to arm, TrackBoy falls back to MIDI. After a short startup window an amber banner appears:

`BRIDGE NOT FOUND — MIDI FALLBACK MODE (INSTALL CLIP-BRIDGE FOR NATIVE CLIPS)`

The banner disappears when the bridge connects.

### Disable or uninstall the bridge

To uninstall:

```sh
ssh -t root@<MPC_IP> "sh /data/mpc-addins/clip-bridge/uninstall.sh"
```

To leave it installed but disabled, create the file `/data/mpc-addins/clip-bridge/disabled` and restart the MPC app (`systemctl restart acvs`), or set `MPC_CLIP_BRIDGE_DISABLE=1` in the environment used to launch MPC.

## Building from source

You will need Docker, Python 3, and a checkout of [open-mpc/mpc-vst-plugins](https://github.com/open-mpc/mpc-vst-plugins). The VST2 loop patch in this repo is tested against commit `a409770a3b61402877ca384c97c40934104be2fe`. To build the combined release zip you also need a checkout of mpc-clip-bridge.

```sh
# Host unit tests
make test

# Optional: VST2 + fake-ALSA host tests
MPC_VST=/path/to/mpc-vst-plugins make host-test

# Cross-compile the ARM VST2 plugin and skin (Docker, linux/arm/v7)
MPC_VST=/path/to/mpc-vst-plugins ./mpc/build.sh

# Full release zip (plugin + armhf and aarch64 clip-bridge)
MPC_VST=/path/to/mpc-vst-plugins MPC_CLIP_BRIDGE=/path/to/mpc-clip-bridge ./mpc/package_release.sh
```

`./mpc/build.sh` copies the Open MPC VST2 wrapper into `mpc/build/` and applies `mpc/vst2-loop.patch` there; it does not modify the SDK checkout.

If `MPC_VST` or `MPC_CLIP_BRIDGE` are unset, `./mpc/package_release.sh` looks for the SDK at `mpc-vst-plugins` next to this project, `/tmp/open-mpc-vst-plugins`, or `~/projects/mpc-vst-plugins`, and for the bridge at `~/projects/mpc-clip-bridge`. It will not build a zip without the bridge unless you run `python3 mpc/stage.py --no-bridge`.

The skin uses Titillium Web from `$MPC_VST/tools/html_art/fonts`, passed through `TRACKERBOY_SKIN_FONT_DIR`.

The packaged archive is written to `mpc/build/TrackBoy-grid-mpc3.10.1.zip`.

A small optional Mac helper in `mac_keyboard/` can type into the grid through MPC Remote Screen Viewer. See `mac_keyboard/README.md`.

## Known limitations

- mpc-clip-bridge is experimental. Gen 2 support is untested on hardware, and the original Force is not supported.
- A firmware update that changes the MPC binary will stop the bridge from arming until a matching profile is added. TrackBoy then stays in MIDI mode.
- The bridge has to be installed separately and loaded when the MPC app starts.
- In native mode, audio tracks and TrackBoy's own host track are skipped.
- A MIDI destination can show as OFF if the device is missing or ambiguous. Stop playback when connecting or disconnecting devices.

## Credits

- Built on the [open-mpc/mpc-vst-plugins](https://github.com/open-mpc/mpc-vst-plugins) SDK (MIT licence, © sd88me), including the VST2 wrapper, skin tools, and Titillium Web fonts (SIL Open Font License).
- The optional mpc-clip-bridge addin is a companion project, bundled in the release zip, and follows [open-mpc addin conventions](https://github.com/open-mpc/mpc-vst-plugins).
- Parts of this project were written with the help of AI coding tools.

## Licence

TrackBoy is released under the MIT License. See [LICENSE](LICENSE). Third-party components keep their own licences.

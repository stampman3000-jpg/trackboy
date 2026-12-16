# TrackBoy

Put a tracker grid on your MPC and write patterns with the pads or a USB keyboard.

[Watch the TrackBoy demo](https://youtu.be/gORNSxW_34A)

![TrackBoy's step grid on the MPC](screenshots/trackboy.png)

On its own TrackBoy sequences over MIDI. With the optional Clip Bridge addin it can also read and write MPC sequence clips directly, using the MPC's own undo.

## Features

- A tracker-style step grid with step and track popups, copy/paste, and undo/redo
- Dynamic per-project track columns in native mode (up to 32 tracks, shown eight at a time), plus a track page stepper
- Up to four polyphonic voices per step on a track
- Eight pattern slots
- Per-track MIDI destination and channel, scales, swing, and velocity modes
- A Euclid fill tool (pulses, rotate, note, and velocity), with undo
- View persistence across sessions
- USB keyboard play and edit, straight into the MPC (see [USB keyboard](#usb-keyboard))
- Optional native clip editing through `mpc-clip-bridge`
- Automatic MIDI fallback, with a top-bar warning banner when the bridge is not connected

TrackBoy 1.2.0 adds a Track Edit icon on the MPC Main screen while keeping the 1.1.1 Grid, Guide and popup layout.

## Install

Install TrackBoy from the OpenMPC Plugin Manager or download **1.1.1**. [TrackBoy catalogue page](https://open-mpc.github.io/p/trackboy.html) · [Plugin Manager setup](https://open-mpc.github.io/install.html) · [TrackBoy 1.1.1](https://github.com/stampman3000-jpg/trackboy/releases/tag/v1.1.1)

- **Gen1** uses `TrackBoy-1.1.1-mpc-armv7.zip`.
- **Gen2** uses `TrackBoy-1.1.1-mpc-aarch64.zip`.

For a manual install on MPC OS 3.10.1 or later, turn on **Enable Enhancements** and **External Plugin Support** in **Preferences → Enhancements**. Copy `portable/Stampman3000 - VST - TrackBoy/` into `VST2 Plugins/` at the root of your drive and load TrackBoy as an external instrument. [Manual and scripted installation](INSTALL.md)

For native clip editing, install the standalone Clip Bridge addin for your generation. It needs Developer Mode SSH and a supported firmware build. Back up your projects first. [Clip Bridge install guide](https://github.com/stampman3000-jpg/mpc-clip-bridge#install)

## Compatibility

TrackBoy **1.1.1** was tested on a Gen1 **MPC One running MPC OS 3.10.1.12**. The Gen2 archive is built and tested offline. Gen2 hardware testing is pending. The original Akai Force runs TrackBoy in MIDI mode. [Hardware test log](tested.json)

### MIDI fallback

If you skip `clip-bridge`, disable it, or update MPC OS so the bridge safely refuses to arm, TrackBoy runs in MIDI mode and displays an amber top-bar banner:

`BRIDGE NOT FOUND — MIDI FALLBACK MODE (INSTALL CLIP-BRIDGE FOR NATIVE CLIPS)`

The banner disappears automatically when the bridge connects.

### Disable or uninstall the bridge

- **Uninstall:** `ssh -t root@<MPC_IP> "sh /data/mpc-addins/clip-bridge/uninstall.sh"`
- **Disable without uninstalling:** `touch /data/mpc-addins/clip-bridge/disabled && systemctl restart acvs` (or set `MPC_CLIP_BRIDGE_DISABLE=1`).

## USB keyboard

New in 1.1.0: plug a USB keyboard into the MPC and TrackBoy reads it directly. No Mac, no extra software. TrackBoy opens the keyboard read-only and never grabs it, so the MPC keeps receiving the same keys.

**When it acts.** Keys only reach TrackBoy while TrackBoy's own screen is showing and no popup, file dialog or naming keyboard is open. Typing a project, track or file name on the MPC stays on the MPC, and any held notes are released the moment you leave. With [Clip Bridge](https://github.com/stampman3000-jpg/mpc-clip-bridge) **1.3.0 or newer** installed, focus is detected instantly. Without it, TrackBoy falls back to watching whether the MPC is still redrawing its screen, which can take up to about 0.6 s to notice you've left.

| Keys | Action |
|---|---|
| `A W S E D F T G Y H U J K O L` | Play notes, a piano layout from C up to the D above (base octave C3, shifted by `Z` and `X`) |
| `Z` / `X` | Octave down / up |
| Arrow keys | Move the cursor |
| `Shift` + `Up` / `Down` | Extend a selection over a range of steps |
| `Alt` / `Option` + `Up` / `Down` | Transpose the selected step(s) by one semitone |
| `Enter` / keypad `Enter` | Open the step popup |
| `Esc` | Close the popup |
| `Backspace` / `Delete` | Clear the step |
| `Ctrl` (or `Cmd`) + `A` / `X` / `C` / `V` | Select all / cut / copy / paste |
| `Ctrl` (or `Cmd`) + `Z`, + `Shift` + `Z` | Undo, redo |
| `Space` | Play / stop the MPC (needs Clip Bridge 1.3.0 or newer; otherwise it does nothing) |

Holding `Ctrl` (or `Cmd`) also acts as the multi-select toggle, like holding it while clicking.

**Native and MIDI mode.** In native mode (Clip Bridge connected) notes and shortcuts edit the live MPC clips and TrackBoy's saved pattern bank, and Undo and Redo follow the native rules described under Known limitations. In MIDI mode (Clip Bridge missing, or the mode switched to MIDI) they edit TrackBoy's own pattern engine instead. Space works whenever Clip Bridge 1.3.0+ is running.

**Tested and untested.** Verified on a Gen 1 MPC One (MPC OS 3.10.1.12) with a wired USB keyboard: notes, shortcuts, the focus gate in naming screens and dialogs, and Space play/stop. Bluetooth keyboards on Bluetooth-equipped MPCs should appear as ordinary keyboards and work the same way, but this is **untested** (the MPC One has no Bluetooth). Gen 2 builds are untested on hardware.

## Building from source

You will need Docker (`arm32v7/gcc:11-bullseye` and `arm64v8/gcc:12-bookworm`), Python 3 + Pillow, a pinned checkout of [open-mpc/mpc-vst-plugins](https://github.com/open-mpc/mpc-vst-plugins) at commit `a409770a3b61402877ca384c97c40934104be2fe` (`MPC_VST`, for `vst2-loop.patch`), a current `open-mpc/mpc-vst-plugins` `main` checkout (`OPEN_MPC`, for `tools/sdk_release.py` and `tools/catalog_check.py`), and `mpc-clip-bridge` (`MPC_CLIP_BRIDGE`) if building the optional bridge zip.

```sh
# Host unit tests
make test

# Optional: VST2 + fake-ALSA host integration tests
MPC_VST=/path/to/open-mpc-a409770 make host-test

# Cross-compile both armv7 + aarch64 TrackBoy VST2 plugins and skin
MPC_VST=/path/to/open-mpc-a40977 ./mpc/build.sh

# Build and check both catalogue zips plus the optional local bridge bundle
MPC_VST=/path/to/open-mpc-a40977 \
OPEN_MPC=/path/to/open-mpc-main \
MPC_CLIP_BRIDGE=/path/to/mpc-clip-bridge \
  ./mpc/package_release.sh
```

`./mpc/build.sh` copies the Open MPC VST2 wrapper into `mpc/build/` and applies `mpc/vst2-loop.patch` there without modifying the SDK checkout. Pass `ARCH=armv7` or `ARCH=aarch64` to build a single target.

Use `python3 mpc/stage.py --no-bridge` after building to package TrackBoy alone. Packaged archives are written to `dist/`.

- `dist/TrackBoy-1.2.0-mpc-armv7.zip`
- `dist/TrackBoy-1.2.0-mpc-aarch64.zip`
- `dist/clip-bridge-1.2.0.zip` (combined companion archive produced by the source packager. The beta install guide uses Clip Bridge's standalone zips.)

The skin uses Titillium Web from `$MPC_VST/tools/html_art/fonts`, passed through `TRACKERBOY_SKIN_FONT_DIR`.

A small optional Mac helper in `mac_keyboard/` can still type into the grid through MPC Remote Screen Viewer. See `mac_keyboard/README.md`. If you have a USB keyboard on the MPC itself, use that instead.

## Known limitations

- `mpc-clip-bridge` is optional and experimental. Gen 2 (`aarch64`) builds of both the plugin and bridge are untested on hardware, and the original Force is not supported by the bridge.
- A firmware update that changes `/usr/bin/MPC` stops the bridge from arming (GNU Build ID + hook prologue gate) until a matching profile is added; TrackBoy stays in MIDI mode.
- The bridge must be installed separately so it loads when the MPC app starts.
- In native mode, audio tracks and TrackBoy's own host track are skipped.
- After a native pattern switch, MPC Undo can revert live Main clips or track loop lengths. TrackBoy keeps the bank copies of the tracks the switch rewrote. Switch away and back to write the saved pattern to Main again. The Grid's Undo and Redo buttons direct you to MPC Undo in native mode.
- While the MPC is playing, a manual pattern change waits and then switches. It waits for the sequence loop when cycle locators are set, otherwise for the next bar, and it switches immediately if neither is known. Stopping applies a waiting change. Choosing the current pattern again cancels it, and the last choice wins. The UI shows `n > m` and `[Pn>Pm]` while a change is waiting. The switch can still land a little after the loop, and tracks with their own loop lengths may not all restart on step 1.
- Native pattern switches write to Main as the bridge processes each track, one track at a time. MPC Undo can still revert those clips afterwards.
- Loading a project saved before native pattern banks were persisted clears any stale bank and captures the active pattern.
- The USB keyboard needs a keyboard that shows up as a standard Linux input device. Only wired USB has been tested. Space play/stop and instant focus need Clip Bridge 1.3.0 or newer.
- A MIDI destination can show as OFF if the device is missing or ambiguous. Stop playback when connecting or disconnecting devices.

## Credits

- Built on the [open-mpc/mpc-vst-plugins](https://github.com/open-mpc/mpc-vst-plugins) SDK (MIT licence, © sd88me), including the VST2 wrapper, skin tools, catalog release packager, and Titillium Web fonts (SIL Open Font License).
- The optional `mpc-clip-bridge` addin is a separate companion project following [open-mpc addin conventions](https://github.com/open-mpc/mpc-vst-plugins).
- Parts of this project were written with the help of AI coding tools.

## Licence

TrackBoy is released under the MIT License. See [LICENSE](LICENSE). Third-party components keep their own licences.

If you make a tune with TrackBoy, you can [buy me a coffee](https://paypal.me/johnnybarter1).

## More from Stampman3000

- **Instruments** — [Twenty](https://github.com/stampman3000-jpg/twenty) ([catalogue](https://open-mpc.github.io/p/twenty.html)), [Phase](https://github.com/stampman3000-jpg/phase) ([catalogue](https://open-mpc.github.io/p/phase.html)), [OP3000](https://github.com/stampman3000-jpg/op3000) ([catalogue](https://open-mpc.github.io/p/op3000.html)), [Sidboy](https://github.com/stampman3000-jpg/sidboy) ([catalogue](https://open-mpc.github.io/p/sidboy.html)), [Resonator](https://github.com/stampman3000-jpg/mpc-resonator) ([catalogue](https://open-mpc.github.io/p/resonator.html))
- **Effects and recording** — [Twenty FX](https://github.com/stampman3000-jpg/twenty) ([catalogue](https://open-mpc.github.io/p/twenty-fx.html)), [Voxman](https://github.com/stampman3000-jpg/voxman) ([catalogue](https://open-mpc.github.io/p/voxman.html)), [Voxboy](https://github.com/stampman3000-jpg/voxman) ([catalogue](https://open-mpc.github.io/p/voxboy.html)), [Tributary](https://github.com/stampman3000-jpg/mpc-tributary) ([catalogue](https://open-mpc.github.io/p/tributary.html)), [Stream](https://github.com/stampman3000-jpg/mpc-stream) ([catalogue](https://open-mpc.github.io/p/stream.html)), [Recorder](https://github.com/stampman3000-jpg/mpc-recorder) ([catalogue](https://open-mpc.github.io/p/recorder.html))
- **Sequencing and clips** — [Groover](https://github.com/stampman3000-jpg/groover) ([catalogue](https://open-mpc.github.io/p/groover.html)), [MPC Clip Bridge](https://github.com/stampman3000-jpg/mpc-clip-bridge) ([catalogue](https://open-mpc.github.io/p/clip-bridge.html))

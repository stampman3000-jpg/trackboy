# Agent & Engineering Notes (TrackBoy / `trackerboy`)

Concise technical notes for future sessions maintaining the public Grid build of TrackBoy.

## Dual-Mode Architecture (Native Bridge + MIDI Fallback)
- **Auto-detects `/run/mpc-ext.sock`** (`src/mpc_ext_client.{h,c}`):
  - When `mpc-clip-bridge` (`HELLO ready=1`) is present: enters **Native Mode** — mirrors live Main/Sequence (`row=0`), and Patterns 1–8 swap clips on Row 0 via TrackBoy's in-RAM pattern bank.
  - Automatically skips `audio` tracks and TrackBoy's own host track (`plugin`/`name` containing `TrackBoy` or `TrackerBoy`).
  - When `/run/mpc-ext.sock` is absent (or bridge stops): falls back seamlessly to TrackBoy's original ALSA MIDI sequencer mode.
- **Strict Threading Rule:** Never perform synchronous socket I/O in `get_param`, `set_param`, `midi`, `song_pos`, or `render`. All bridge I/O runs on `TbMpcExt`'s background pthread (`~5 Hz` `HELLO` `epoch`/`rev` polling via `pthread_cond_timedwait`, woken immediately on queued edits or pattern switches; UI reads via non-blocking `trylock` snapshots).
- **1-Column Chords:** Each MPC track is pinned to 1 fixed column (`TbMpcLane`) holding up to `TB_MPC_EXT_MAX_VOICES` (4) sorted-by-pitch voices per step (`G4 C5 E5` inline display). Simultaneous pad/key notes within **80 ms** stack onto the same step without double-advancing. Pitch/Velocity/Gate/Timing/`SEMI ±1` edits commit the whole chord in one atomic single-Undo `REPLACE`.
- **Ghost-Note Guard:** In Native Mode, `song_pos()` stops and skips legacy `tb_process()` (MPC itself plays the clips, so TrackBoy never double-fires ALSA) and `midi()` skips legacy ALSA `SEQ_SUBS` audition AND filters out any stray notes played back from TrackBoy's own MPC host track (`self_note[]`).
- **Scales:** `TB_SCALE_RYTM = 6` (`16..27`, `E-1..D#0`) and `TB_SCALE_MPC_DRUMS = 7` (`36..51`, `C1..D#2` Bank A Pads A01–A16). Existing saved banks keep `RYTM` at index 6 for full backward compatibility.

## SDK and Builds
- Point `MPC_VST` at Open MPC commit `a409770a3b61402877ca384c97c40934104be2fe` for the build and wrapper patch. Use an Open MPC `main` checkout in `OPEN_MPC` for current catalogue tools. [Open MPC source](https://github.com/open-mpc/mpc-vst-plugins)
- `./mpc/build.sh` copies the VST2 wrapper into `mpc/build/` and applies `mpc/vst2-loop.patch` there; it does not modify the SDK checkout.
- `python3 mpc/stage.py --no-bridge` stages the plugin without the optional native bridge. Use the public Clip Bridge checkout for local integration testing.

## Standard Verification Commands

```sh
# Host unit tests
make test

# VST2 and fake ALSA host integration
MPC_VST=/path/to/open-mpc-pinned make host-test

# Build both arms, check the skin and stage the plugin
MPC_VST=/path/to/open-mpc-pinned ./mpc/build.sh
python3 tests/test_skin.py
python3 mpc/stage.py --no-bridge
```

## Skin & Packaging Gotchas
- TrackBoy 1.2.0 keeps the 1.1.1 Grid and popup layout and generates a 64 × 64 Track Edit icon alongside the Sounds tile.
- **`mpc/params.lock` is append-only:** Never reorder existing VST parameter keys (MPC binds automation by index).
- **`mpc/skin_post.py`:**
  - Any new Grid bottom-bar button MUST be added to the `acceptsHWFocus = 'No'` allowlist (`COPY`, `PASTE`, `UNDO`, `REDO`, `CLR STEP`, `CLEAR TRACK`) or it will steal data-wheel focus and fail `tests/test_skin.py`.
  - `button_labels` uses `(key, label)` tuples (not a `key`-only dict) so two buttons sharing a key (e.g. `clear` on Step Popup `"REST"` and Grid `"CLR STEP"`) both receive 2x-supersampled artwork.
- Before packaging, confirm `mpc/skin_post.py` produced a current 270 × 110 PNG at `Plugin Skins/browser_images/soundsmode.png`. Generate and commit a matching tile change if the tile is missing or stale. Verify it in both zips. Keep tile-only fixes out of releases and catalogue PRs.

## Packaging and releases

Run `./mpc/package_release.sh` with `MPC_VST`, `OPEN_MPC` and `MPC_CLIP_BRIDGE` pointing at the pinned wrapper, current catalogue tools and public bridge sources. It builds and checks one TrackBoy catalogue zip per architecture in `dist/`, plus a local companion bundle. Published TrackBoy zips carry the plugin, and the optional addin ships from the Clip Bridge repo. [Installation guide](INSTALL.md)

- For folder-only MPC deploy zips, archive the staged plugin folder at the root. Use only `file32` for Gen1 and only `file64` for Gen2. Keep numeric `X.Y.Z` and UID `TBG2` in `plugin.json`. Exclude `.sh` and `.DS_Store`. Use `pluginList-arm-64bit` for Gen2 legacy registration.
- Catalogue releases require public source, documented build flags, both builds and a tag at the build commit. Record completed hardware runs in `tested.json`. Keep old release zips intact and ship any fix as a new version.

## Rules
- Commit as Stampman3000 `<stampman3000@gmail.com>`.
- Keep private files, home paths, LAN IPs, `build/`, `dist/`, binaries and zips out of git.
- Do not touch `drumgrid/` (that tree lives in the clip-bridge checkout and stays untracked).
- Ask Johnny before any MPC access, push, remote change, tag, release, PR or other public action.

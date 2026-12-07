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
- **Pinned Open MPC VST SDK:** Clone `open-mpc/mpc-vst-plugins` at commit `a409770a3b61402877ca384c97c40934104be2fe` (cached at `/tmp/open-mpc-vst-plugins`) and pass `MPC_VST=/tmp/open-mpc-vst-plugins`. Do NOT use older mirrors incompatible with `mpc/vst2-loop.patch`.
- `./mpc/build.sh` copies the VST2 wrapper into `mpc/build/` and applies `mpc/vst2-loop.patch` there; it does not modify the SDK checkout.
- The combined release zip (VST2 + armhf/aarch64 clip-bridge) is built with `./mpc/package_release.sh`. Set `MPC_CLIP_BRIDGE` if the addin checkout is not at `~/projects/mpc-clip-bridge-public`. `python3 mpc/stage.py --no-bridge` stages the plugin only.

## Standard Verification Commands

CI runs both host test targets, builds both architectures, runs the skin tests, and uses `python3 mpc/ci_release_check.py` to validate the plugin-only workflow artifacts.

```sh
# 1. Host unit tests (5 suites, -Wall -Wextra -Werror)
make test

# 2. VST2 + fake ALSA host integration tests
MPC_VST=/tmp/open-mpc-vst-plugins make host-test

# 3. ARM32 VST2 + skin check + skin tests + stage
MPC_VST=/tmp/open-mpc-vst-plugins ./mpc/build.sh
python3 tests/test_skin.py
python3 mpc/stage.py

# 4. Combined release zip (plugin + clip-bridge)
MPC_VST=/tmp/open-mpc-vst-plugins MPC_CLIP_BRIDGE=~/projects/mpc-clip-bridge-public ./mpc/package_release.sh
```

## Skin & Packaging Gotchas
- **`mpc/params.lock` is append-only:** Never reorder existing VST parameter keys (MPC binds automation by index).
- **`mpc/skin_post.py`:**
  - Any new Grid bottom-bar button MUST be added to the `acceptsHWFocus = 'No'` allowlist (`COPY`, `PASTE`, `UNDO`, `REDO`, `CLR STEP`, `CLEAR TRACK`) or it will steal data-wheel focus and fail `tests/test_skin.py`.
  - `button_labels` uses `(key, label)` tuples (not a `key`-only dict) so two buttons sharing a key (e.g. `clear` on Step Popup `"REST"` and Grid `"CLR STEP"`) both receive 2x-supersampled artwork.
- **MPC deployment (`<mpc-ip>`):**
  - Plugin folder: `/media/EOS_DIGITAL/VST2 Plugins/Stampman3000 - VST - TrackBoy/` (SD card is FAT/exFAT: use `tar --no-same-owner --no-same-permissions`).
  - Back up the installed plugin before overwriting `.so` or `Plugin Skins/`.
  - `sync && systemctl restart acvs` after deploying.

## Rules
- Commit as Stampman3000 `<stampman3000@gmail.com>`.
- Never commit `build/`, `*.so`, `*.zip`, or other build outputs.
- Do not touch `drumgrid/` (that tree lives in the clip-bridge checkout and stays untracked).
- Ask before deploying to an MPC (ssh/scp/install), and before any git push, remotes, or releases.

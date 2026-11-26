# Agent & Engineering Notes (TrackBoy / `trackerboy`)

Concise technical notes for future sessions maintaining TrackBoy (both the private 3-tab build and the public 1-tab Grid build).

## Dual-Mode Architecture (Native Bridge + MIDI Fallback)
- **Auto-detects `/run/mpc-ext.sock`** (`src/mpc_ext_client.{h,c}`):
  - When `mpc-clip-bridge` (`HELLO ready=1`) is present: enters **Native Mode** — Pattern 1 mirrors Main/Sequence (`row=0`), Patterns 2–8 mirror Clip Matrix Rows 1–7 (`row=1..7`).
  - Automatically skips `audio` tracks and TrackBoy's own host track (`plugin`/`name` containing `TrackBoy` or `TrackerBoy`).
  - When `/run/mpc-ext.sock` is absent (or bridge stops): falls back seamlessly to TrackBoy's original ALSA MIDI sequencer mode.
- **Strict Threading Rule:** Never perform synchronous socket I/O in `get_param`, `set_param`, `midi`, `song_pos`, or `render`. All bridge I/O runs on `TbMpcExt`'s background pthread (`~5 Hz` `HELLO` `epoch`/`rev` polling via `pthread_cond_timedwait`, woken immediately on queued edits or pattern switches; UI reads via non-blocking `trylock` snapshots).
- **1-Column Chords:** Each MPC track is pinned to 1 fixed column (`TbMpcLane`) holding up to `TB_MPC_EXT_MAX_VOICES` (4) sorted-by-pitch voices per step (`G4 C5 E5` inline display). Simultaneous pad/key notes within **80 ms** stack onto the same step without double-advancing. Pitch/Velocity/Gate/Timing/`SEMI ±1` edits commit the whole chord in one atomic single-Undo `REPLACE`.
- **Ghost-Note Guard:** In Native Mode, `song_pos()` stops and skips legacy `tb_process()` (MPC itself plays the clips, so TrackBoy never double-fires ALSA) and `midi()` skips legacy ALSA `SEQ_SUBS` audition AND filters out any stray notes played back from TrackBoy's own MPC host track (`self_note[]`).
- **Scales:** `TB_SCALE_RYTM = 6` (`16..27`, `E-1..D#0`) and `TB_SCALE_MPC_DRUMS = 7` (`36..51`, `C1..D#2` Bank A Pads A01–A16). Existing saved banks keep `RYTM` at index 6 for full backward compatibility.

## Build Variants (Private 3-Tab vs. Public 1-Tab Grid)
- **Private build (default, `TRACKERBOY_PUBLIC=0`):** Full 3-tab UI (`GRID`, `PATTERN`, `RULES`).
- **Public build (`TRACKERBOY_PUBLIC=1`):** Clean 1-tab `GRID` UI only (omits `PATTERN` morph and `RULES` tabs, keeps identical 512-parameter `params.lock` indices for 100% project compatibility).
- **Pinned Open MPC VST SDK:** Clone `open-mpc/mpc-vst-plugins` at commit `a409770a3b61402877ca384c97c40934104be2fe` (cached at `/tmp/open-mpc-vst-plugins`) and pass `MPC_VST=/tmp/open-mpc-vst-plugins`. Do NOT use older mirrors incompatible with `mpc/vst2-loop.patch`.

## Standard Verification Commands
```sh
# 1. Host unit tests (7 suites, -Wall -Wextra -Werror)
make test

# 2. VST2 + fake ALSA host integration tests
MPC_VST=/tmp/open-mpc-vst-plugins make host-test

# 3. Private 3-tab ARM32 build + skin check + skin tests + stage
MPC_VST=/tmp/open-mpc-vst-plugins ./mpc/build.sh
python3 tests/test_skin.py
python3 mpc/stage.py

# 4. Public 1-tab Grid ARM32 build + skin check + skin tests + stage
TRACKERBOY_PUBLIC=1 MPC_VST=/tmp/open-mpc-vst-plugins ./mpc/build.sh
TRACKERBOY_PUBLIC=1 python3 tests/test_skin.py
TRACKERBOY_PUBLIC=1 python3 mpc/stage.py
```

## Skin & Packaging Gotchas
- **`mpc/params.lock` is append-only:** Never reorder existing VST parameter keys (MPC binds automation by index).
- **`mpc/skin_post.py`:**
  - Any new Grid bottom-bar button MUST be added to the `acceptsHWFocus = 'No'` allowlist (`COPY`, `PASTE`, `UNDO`, `REDO`, `CLR STEP`, `CLEAR TRACK`) or it will steal data-wheel focus and fail `tests/test_skin.py`.
  - `button_labels` uses `(key, label)` tuples (not a `key`-only dict) so two buttons sharing a key (e.g. `clear` on Step Popup `"REST"` and Grid `"CLR STEP"`) both receive 2x-supersampled artwork.
- **MPC One Deployment (`192.168.2.2`):**
  - Plugin folder: `/media/EOS_DIGITAL/VST2 Plugins/johnny - VST - TrackBoy/` (SD card is FAT/exFAT: use `tar --no-same-owner --no-same-permissions`).
  - Always keep backups under `/media/EOS_DIGITAL/TrackerBoy-backups/` before overwriting `.so` or `Plugin Skins/`.
  - `sync && systemctl restart acvs` after deploying.

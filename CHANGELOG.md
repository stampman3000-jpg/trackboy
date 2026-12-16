# Changelog

## 1.2.0

- Increased Grid and popup text, buttons and stepper touch targets.
- Added a Track Edit icon and kept the 16-row tracker view.

## 1.1.1 — 2026-12-03

- Fix: notes written into a pattern from outside TrackBoy (MPC grid edits, overdubs, bridge writes) after a pattern switch are now kept in that pattern instead of being replaced by the old copy — including when a track in a new pattern reuses the same clip as an earlier pattern. MPC Undo straight after a switch is still protected.

## 1.1.0 — 2026-12-03

- Native USB/Bluetooth keyboard input directly on the MPC (`src/native_keys.{h,c}`): piano note entry (`A..L`, `Z`/`X` octave shift), cursor navigation, selection, transpose, cut/copy/paste, and undo/redo without an external Mac helper.
- Clip Bridge 1.3.0 `FOCUS` gate so keys only reach TrackBoy while its own screen is visible and no MPC popup, file dialog, or naming keyboard is open (with UI-activity fallback when the bridge is absent).
- `Space` transport toggle via Clip Bridge 1.3.0 `PLAY_TOGGLE`.

## 1.0.1 — 2026-12-01

- Queued native pattern switches until loop wrap / next bar / stop while playing.
- Sparse persistence (`|NB1:`) of native pattern bank slots 2–8 in plugin state, plus 128-step (8-bar) patterns and view-only guards for oversized clips.
- NATIVE/MIDI mode switch, dynamic project track columns, multi-step selection, and catalogue-standard Gen 1 (`armv7`) + Gen 2 (`aarch64`) packaging.

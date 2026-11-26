# TrackerBoy: next passes

Updated 17 November 2026. Grid 1.8.0 is installed on the Gen1 MPC One.
Johnny confirmed Shift-jog range selection,
range copy/paste and undo; one MIDI output was visible for the running Grid.
Keep each pass small and verify it on the MPC before building on it.

## 1. Jog focus after editing

- Johnny reports that scrolling stops after copying or pasting, including a
  single-step paste; reselecting a track can result in a jump to the bottom.
- Record the actual Grid cursor writes and focus transitions before deciding
  on a fix. Setting every cell to `acceptsHWFocus: Yes` in 1.6 did not solve
  the problem. Preserve the working Shift-jog range and double-tap popups.
- A Grid-like silent probe showed COPY/PASTE taking wheel focus. Setting the
  editing buttons to `acceptsHWFocus: No` preserved touch and kept the wheel
  moving after COPY/PASTE; Johnny confirmed this on the One. Grid 1.7 also
  ignores fractional wheel writes on edit buttons to prevent repeat edits.
  Johnny confirmed the integrated Grid keeps scrolling after COPY/PASTE.
- Check normal and Shift jog after single and range COPY/PASTE, after touching
  other controls, on both banks and at page and end-of-pattern boundaries.

## 2. Copy full patterns

- Provide COPY PATTERN and PASTE PATTERN between the eight slots. Include all
  eight tracks, their steps, conditions and per-track settings. Keep global
  settings global. Make replacing a destination reversible with undo.
- Johnny confirmed the copy and undo on the One. He plans to test save/reopen
  later; the desktop and silent ARM save/reopen tests passed.

## 3. Per-track velocity

- The DX27 enters explicit, relatively low step velocities. The existing
  track default applies only to steps whose velocity is unset, so it does not
  boost those notes.
- Offer a non-destructive per-track scale, e.g. 100% leaves values alone and
  150% turns 60 into 90, capped at 127; also consider a fixed velocity mode.
  Preserve the stored step values, apply the rule consistently to audition
  and playback, and preserve roll dynamics when using percentage scaling.
- Verify the same pattern at different settings and across save/reopen.
  Johnny confirmed an audible change on the One; save/reopen is still pending.

## 4. Global MIDI input and feedback
Johnny has a workaround for the broad input capture for now.

- Johnny reports that the DX can enter TrackerBoy steps from another MIDI
  track even when TrackerBoy's MPC track has MIDI IN set to Pads. In the
  observed project, MIDI 001 had SEND TO set to Plugin 001 (TrackerBoy),
  which is a direct internal route. Johnny recognised this as an accidental
  routing choice. To isolate input, set SEND TO to <none> on tracks that
  should not feed TrackerBoy, and select a specific MIDI IN on its MPC track.
  The plugin cannot enforce the MPC's input setting from ordinary VST MIDI;
  a save/reopen and unwanted-note test of the corrected route is still useful.
- Add one input selection per Grid instance, shared across its eight tracks
  and patterns: choose the MPC/host input or a particular external MIDI source,
  plus an input channel (1–16 or all). Restore it with the MPC project.
- The plugin currently receives host MIDI bytes without a physical source ID,
  so source filtering after the host has merged inputs is not sufficient.
  Probe whether a direct ALSA subscription to Johnny's selected keyboard port
  can coexist with MPC input, and how to keep pads usable without receiving
  the keyboard twice. The earlier subscription to the MPC's private hardware
  port returned EAGAIN; do not assume the same result for external ports.
- When a source is unavailable, report it rather than silently listening to
  everything. Prevent the plugin's own output or a duplicate host path from
  being recorded as new steps. Check keyboard, pads, other devices, channel
  filtering, playback, reconnect and project save/reopen on the actual rig.
- Keep the existing one MIDI output per instance. A direct-input design may
  require a separate input endpoint; check what MPC exposes in its device list.
- Johnny wants a hardware destination and the shared instance output at the
  same time on the same track channel, so an MPC plugin can receive the notes
  while Digitone II also receives them directly. Grid 1.7.3 sends
  to both paths and tracks their note-offs separately; desktop fake-ALSA tests
  cover channel 3 and a temporary failure on each route; the same silent ARM
  host test passed on the MPC. Johnny confirmed both the Digitone and an MPC
  plugin sound from the same channel-8 track. Grid 1.7.4 is installed with
  Grid 1.7.3 backed up.

## Possible next direction: tracker feel and playing

- Grid 1.7.3 refines the grid colours and buttons while preserving the tested
  geometry and purple selection. An on-screen check found rectangular patches
  behind labels because the generated background was still black. Grid 1.7.4
  fixes the theme generator and was observed on the MPC screen.
- The optional Mac helper uses the existing Akai Network MIDI endpoint; with
  the MPC track input set to REMOTE, a test note reached Grid. Johnny confirmed
  note keys on the first helper build. Johnny confirmed navigation, Backspace
  and Command-C/V on Grid 1.7.3. The helper was corrected to include D in the
  requested AWSEDFTGYHUJKOL layout; Johnny confirmed D and Z/X work.
- Johnny wants to hear incoming notes on the selected track's destination and
  channel. A local change routes AUDITION to that destination and holds a note
  until key-up, with a saved destination/channel for release and retry on send
  failure. Desktop VST/fake-ALSA tests, ARM build and silent fake-ALSA host test
  on the MPC pass; Johnny confirmed held audition through the destination on
  the One. Grid 1.7.4 is installed, and his saved test project reopened with
  notes and routing.
  Entering a note still edits the current step. This monitor is monophonic.
- Chords are on hold. Later, explore up to three or four notes per step and
  left/right selection between notes; dynamic column widths aren't required.
  Current steps and voices are monophonic, so playback, editing, undo, scale,
  MIDI note-offs, backward-compatible project storage and fixed skin geometry
  all need design and testing before making promises about dynamic columns.
- Grid 1.8.0 adds a PATTERN page with instant, end-of-bar and seeded morph
  launches over 1, 2, 4 or 8 bars. It keeps both source and target patterns,
  saves launch settings in the new TBD bank format and cancels on stop. Desktop
  tests cover loop wraps, 3/4, missing meter, failing note-offs, deterministic
  seeds and all-eight-pattern state; silent ARM tests were run on the One.
  It is installed for the first real MPC test, with Grid 1.7.4 backed up at
  `TrackerBoy-backups/grid-1.7.4-20261117-123139`. A separate test project
  copy is important because older builds cannot read TBD state.

## Shared checks

Keep old project data readable, preserve note release and the current output
routing, test off-device first, and back up the installed plugin before an
approved app restart. A real MPC routing save/reopen test with two instances
is still outstanding.

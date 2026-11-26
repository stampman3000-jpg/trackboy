# TrackerBoy Grid

TrackerBoy is an in-progress tracker-style MIDI sequencer for Johnny's Gen1
MPC One. It is independent of the existing MPCBoy, Steps and other plugins.

The first 16-step prototype was installed on MPC OS 3.10.1.12 on 12 November
2026. The MPC initialised it, connected its eight track ports and one audition
port, and Johnny reported that its screen loaded and the prototype worked. The
expanded **TrackerBoy Grid** is a separate plugin, so the first prototype can
remain installed alongside it. The expanded build was installed the same day;
MPC initialised it and connected its eight track ports and audition port. Its
eight-column page was observed on the actual screen, and Johnny reported that
it loaded and worked. Version 1.0.2, with the updated three-page layout and
cycle switches, was installed on the same One after a requested app restart;
Johnny reported that it worked. The 1.0.3 tracker-style grid revision was
installed after another requested app restart, and Johnny reported it was
closer to the reference. Version 1.0.4 makes entry advance global, replaces
the bend control with microtiming, and uses MPC note names. It was installed
after a requested app restart; the plugin opened, its MIDI client appeared,
and its TIMING inspector was visible. Johnny confirmed that global entry
advance, the TIMING control and the C-2 note worked on the MPC. Project
save/reopen and measured timing accuracy still need device checks.
Version 1.1.0 adds eight project pattern slots, per-track MIDI destination
selection and revised condition buttons. It was installed after a requested
app restart. The new screen opened and the Digitone II was visible and
selectable in the destination picker. Johnny reported that MIDI destination
selection worked, but the condition switches flashed back instead of staying
set. MPC project save/reopen still needs hands-on confirmation.
Version 1.2.0 separates the condition lights from the touch triggers and adds
track scales, global swing, a MUSIC Q-Link bank and tighter captions. It has
been installed after a requested app restart. Its fake-ALSA VST host tests also
passed on the MPC's ARM processor. Johnny confirmed that the revised condition
lights and playback work on the MPC. A real project save/reopen retained two
different patterns, their conditions and the Digitone destination; Johnny also
confirmed that the RYTM scale and swing work. The other slots and saving the
new scale/swing settings still need a hands-on device check.

Version 1.3.0 adds a full-width eight-track grid, step and track popups,
Euclidean note generation, jog-wheel row navigation and duration-based rolls.
The separate input probe verified bounded jog travel and double-tapping a cell
on the One. Johnny confirmed both integrated popups open, the jog wheel moves
the Grid selection, and a five-pulse C3 Euclidean fill is editable and can be
undone and redone. New-roll playback and project persistence need device tests.
The desktop VST host and a silent fake-MIDI host on the MPC passed save/load,
Euclidean and new-control tests. Version 1.2.0 is backed up on the device.
Version 1.4.0 adds a shared scale and root, reversible note scaling, a cursor
guard and larger popup values. It is installed with version 1.3.0 backed up;
its silent fake-MIDI host passed on the MPC. Johnny confirmed that a saved
project's notes and MIDI destination returned, repeated taps stayed on the
current page, and the Close button sits correctly. Johnny also confirmed that
changing C major to D major transposes C to D, Chromatic restores C, and a
played C# snaps to C and returns to C# in Chromatic. A saved project reopened
with the shared key, scale, root and notes intact. Johnny also confirmed that
RYTM wraps C3 to C0 and Chromatic restores C3.

Version 1.5.0 uses one uniquely named MIDI output per plugin instance. Desktop
and silent on-device tests cover two instances and restoring their saved output
identities. It was installed on the One on 13 November 2026; the previous
Grid is backed up at `TrackerBoy-backups/grid-1.4.0-20261113-112828` on the
SD card. Real MPC project routing and save/reopen still need hardware checks.
Input Probe 0.4.0 was installed alongside it to investigate whether Shift
plus jog can be distinguished for multi-step selection.

Version 1.6.0 uses Shift plus jog to extend a contiguous selection in
one track. COPY preserves every step in that range, including rests; tapping
a destination and pressing PASTE copies the range as one undoable operation.
Selections can cross row pages, and a paste that would exceed row 64 is
refused with a message. A normal tap or jog returns to single-step selection.
Its grid cells also reclaim jog focus after another control was touched. It was
installed on 13 November 2026, with the previous Grid backed up at
`TrackerBoy-backups/grid-1.5.0-20261113-115903` on the SD card. Johnny
confirmed that Shift plus jog highlights a range and that range copy, paste
and undo work on the MPC. The focus change did not solve everything: after
COPY or PASTE, Johnny had to reselect the track, and the jog could jump to the
bottom. This needs further investigation. That version did not implement
Shift plus tap; the later Mac helper adds Shift-click (see below).

Version 1.7.0 adds full-pattern copy/paste, per-track recorded/scaled/fixed
velocity, and MIDI destination/channel touch arrows on both banks. Its editing
buttons no longer take wheel focus: Johnny confirmed the fix in the silent
Grid-like probe. Desktop and silent on-device ARM tests passed, including
eight-pattern save/load with the new settings. It was installed on 13 November
2026, with Grid 1.6.0 backed up at
`TrackerBoy-backups/grid-1.6.0-20261113-175311`. Johnny confirmed that jogging
continues after COPY/PASTE, that the MIDI arrows and Q-Links work, and that the
velocity modes audibly change the output. Pattern copy and undo also work on
the MPC. Johnny plans to test project save/reopen later. New velocity settings
use the TBC project format; keep a project copy for opening with older Grid builds.

Version 1.7.3 was installed on 14 November 2026, with 1.7.0 backed up at
`TrackerBoy-backups/grid-1.7.0-20261114-081932`. It sends each track to the
instance output even when a direct hardware destination is selected, updates
audition to follow that destination until key release, and refines the grid
skin. The optional Mac keyboard adds notes, navigation, delete and copy/paste;
see `mac_keyboard/README.md`. Desktop tests and a silent fake-ALSA ARM host on
the MPC passed. Johnny confirmed Mac note entry, arrow navigation, Backspace,
copy/paste and simultaneous Digitone/MPC plugin playback on the same channel.
The Mac note path uses the MPC track's REMOTE input. On 1.7.4 Johnny confirmed
that the saved test project reopened with notes and routing, and that a held
keyboard note auditioned through the selected track until release.

Version 1.7.4 was installed on 14 November 2026, with 1.7.3 backed up at
`TrackerBoy-backups/grid-1.7.3-20261114-083033`. It corrects the generated
screen background so the label patches blend with the grid; this was observed
on the MPC screen. Johnny confirmed D and the Z/X octave controls work with
the corrected Mac keyboard mapping.

Version 1.8.0 was installed on 17 November 2026, with 1.7.4 backed up at
`TrackerBoy-backups/grid-1.7.4-20261117-123139`. The pattern transition engine
passed desktop and silent ARM tests, including host loops and old project
formats. Johnny confirmed the saved project's notes and destinations returned,
and that the PATTERN page and transitions worked, but reported a loud jump
during a morph.

Version 1.8.1 was installed on 17 November 2026, with 1.8.0 backed up at
`TrackerBoy-backups/grid-1.8.0-20261117-125615`. It uses each pattern's own
track velocity settings for its steps during a morph and adds Shift-click range
selection through the updated Mac keyboard helper. Desktop and silent MPC ARM
tests passed. Johnny confirmed that his saved notes and destinations returned,
the loud jump was gone, and Shift-click highlighted a range on the real setup.

Version 1.8.2 was installed on 17 November 2026, with 1.8.1 backed up at
`TrackerBoy-backups/grid-1.8.1-20261117-132326`. It groups the track popup into
TRACK and TOOLS tabs, and adds Shift-Up / Shift-Down note editing through the
existing Mac keyboard helper. Desktop and silent ARM tests passed. Johnny
confirmed both popup tabs work and that Shift-Up / Shift-Down changes pitch
while the plain arrows continue to move the selection.

The 1.9.0 development build was installed on 20 November 2026. The previous
1.8.2 folder is backed up on the SD card at
`TrackerBoy-backups/grid-1.8.2-20261120-110054`. The installed files passed
the package checksum check and the MPC app restarted successfully. The new
RULES tab offers Avoid/Lock, Interval, Contour, Swap Routes and Borrow Pitch.
Playing and reopening a project through the MPC UI are pending verification.
On the One, the standalone engine benchmark with eight Avoid rules and eight
Interval rules measured 31.7 µs mean, under 223 µs at p99, and 1.38 ms maximum
per simulated 128-frame block. The benchmark excludes the VST wrapper,
ALSA delivery, and the MPC's audio workload.

Version 1.9.2 was installed on 20 November 2026, with 1.9.0 backed up at
`TrackerBoy-backups/grid-1.9.0-20261120-120749`. It adds Borrow Rhythm and
fixes the zero amount inherited when switching from neutral Avoid/Lock to
Swap Routes. Installed files passed the checksum check and the MPC app
restarted. Borrow Rhythm playback in the MPC UI is pending verification.

Version 1.9.3 was installed on 20 November 2026, with 1.9.2 backed up at
`TrackerBoy-backups/grid-1.9.2-20261120-193347`. It introduces the Step dock
and Track inspector. All installed files passed the checksum check and the
MPC app restarted. The new panels still need an on-device touch check.

Version 1.9.5 was installed on 20 November 2026, with 1.9.3 backed up at
`TrackerBoy-backups/grid-1.9.3-20261120-213219`. The package passed all 332
device checksum checks and the MPC app restarted. It adds the updated Rules
panel, grid tags, and selection within the exposed parts of the docks. A
silent ARM VST test exercised the installed plugin's dock navigation, track
selection and Avoid/Lock controls with a fake MIDI backend.

## The pattern screen

- Banks A and B show the same eight-track grid, 16 rows at a time. Tap a cell
  to select it; turn the jog wheel to move up or down that track. A double-tap
  opens the Step dock below ten visible rows. Double-tap a track heading to
  open the Track inspector on the right, with MIDI destination and channel
  at the top and a Tools tab for scales and Euclidean fill. Tap an exposed
  step to select it with the Step dock open. In the inspector, tap an exposed
  heading or use the Track arrows to select any of the eight tracks.
- The grid shows `−` or `+` for microtiming, `R` for a roll and `C` for a
  cycle condition. A dot marks an empty row beyond the track length. Track
  headings show `H` for a hardware destination, `S` and `T` for source and
  target roles in enabled rules, or `M` for mute.
- Bank A's first four Q-Links edit note, velocity, gate and microtiming. Bank B
  edits roll length, rate, end velocity and condition period. The additional
  Q-Link groups provide track, Euclidean and music controls. The popup value
  fields can also be selected and adjusted with the jog wheel or their arrows.
- Use COPY, PASTE, UNDO, REDO and CLEAR TRACK below the grid. HOLD/ADVANCE and
  BY control global note-entry advance; ROWS and PATTERN select the visible
  rows and one of eight complete patterns. Each pattern contains all tracks.
- To copy a pattern, double-tap a track heading, open TOOLS and tap COPY PAT,
  close the popup, select the destination PATTERN, reopen TOOLS and tap PASTE PAT.
  UNDO restores the destination. The copy includes all eight tracks; global
  key, swing and other global controls keep their current values.
- The track popup offers REC, SCALE and FIXED velocity modes. SCALE multiplies
  recorded step and roll velocities by the chosen percentage; FIXED uses one
  velocity for every hit. Audition uses the same rule. Stored step velocities
  are unchanged, so REC restores the recorded dynamics.
- The destination and channel arrows on both grid banks change the same
  per-track output settings as their Q-Links. The MPC track's own MIDI input
  is configured in the MPC channel strip.
- The step popup includes note, velocity, gate, timing, roll, period and offset,
  four track-cycle switches, rest, note-off, reset and step transpose. The
  track popup's TRACK tab holds routing, defaults, velocity and track editing;
  TOOLS holds scales, swing, Euclidean fill and pattern copy/paste.
  SCALE SCOPE selects a per-track or shared scale
  and root; SCALE NOTES switches reversible input and playback scaling on.
  Enabling shared scope for the first time also turns SCALE NOTES on.
- Both popups and jog selection have been confirmed on the MPC. The extra
  Q-Link groups and individual popup controls still need hardware checks. The
  numerical arrows do not auto-repeat.

## Pattern transitions (Grid 1.8.2)

The PATTERN tab chooses a target pattern and transition: INSTANT, END BAR or
MORPH. Set a morph length of 1, 2, 4 or 8 bars and a seed, then tap LAUNCH.
NEW SEED chooses a different repeatable set of step thresholds. The same seed,
patterns and transport position repeat the same changes. The main grid's
pattern arrows still switch immediately.

While playing, END BAR switches at the next bar and MORPH begins there. A
morph gradually plays target-pattern steps in place of source steps; the grid
continues to show the source until the target becomes active. Each step uses
its own pattern's velocity mode, scale, fixed value and default velocity.
Source track lengths, divisions, routing, scales and other defaults apply
during the blend; the target's remaining track settings take over at completion.
Target rows outside its track length act as rests during the transition. Both
stored patterns are preserved.
CANCEL or stopping the transport cancels a blend and leaves the source selected.
When stopped, END BAR switches immediately; MORPH waits for playback.

With the updated Mac keyboard helper enabled and REMOTE selected as the MPC
track's input, Shift-click extends a selection from the current step to a
second step in the same track. COPY and PASTE work on that range; a normal
click selects a single step. Physical Shift plus jog remains available.

The MPC's reported time signature determines bar length; if unavailable, 4/4
is used and the status displays `4/4*`. A signature change during a running
transition takes effect at the next launch. Saving during a transition keeps
the original patterns and settings; reopening starts on the source pattern.
Projects with non-default launch settings use the new `TBD` state format and
cannot be read by older Grid versions. Save a separate project copy for testing.

## Relationships

Tap a row on RULES to see its source, target, action and schedule together.
When Avoid/Lock is selected, the main RULE view shows Intensity, Direction,
Reach, Reach unit and Apply edit. WHEN and RANGE retain the full timing,
pitch range and variation controls. Rules apply across patterns.

The Playback lamp shows when an edit is queued or the selected rule's window
is open. A queued edit shows the current and upcoming settings with the
chosen boundary. IN WINDOW describes the schedule. An individual note can
still be skipped by its conditions or the rule's chance setting.

## Euclidean fill

Open a track popup, tap TOOLS and choose its LENGTH, EUCLID PULSES, ROTATE, BASE
NOTE and VELOCITY. GENERATE distributes the pulses evenly and replaces the
notes and velocities within that track length. Pulses above the track length
are capped at the track length; rotation wraps by that length. Other step
properties and rows beyond the length remain unchanged. UNDO restores the
previous track in one operation. Generated notes are ordinary editable steps
and are saved with the project; the generator's draft controls are per-track
editing conveniences and are not themselves saved.

Notes use MPC octave names: MIDI 0 is C-2, middle C (60) is C3 and 127 is G8.
SCALE NOTES defaults off for existing projects; in
that mode scales constrain only the note Q-Link. When enabled, pad and MIDI
notes snap down to the selected scale, and pattern playback follows that
scale. The source notes are retained: choosing CHROMATIC restores them. A
shared root change transposes each note by the nearest octave's interval,
then applies the selected scale. Notes entered after a key change remember
their entry root. RYTM wraps notes by octave into E-1 through D#0; choosing
CHROMATIC restores their source pitches. Notes at the MIDI range limits may
need to clamp, and their original source pitches are still retained.

Each track has its own MIDI destination and channel. Grid 1.5.0 uses one
shared port per instance and separates tracks by MIDI channel. Earlier versions
used a separate TrackerBoy port per track, so those MPC routes need resetting.
Connected hardware such as Digitone II can also be selected directly; from
1.7.3 the same events also go to the instance output on the track's channel. Device
identities survive saving. An unavailable or ambiguous device is marked OFF.
Stop playback while connecting or disconnecting devices. The direct destination,
conditions, scale and swing worked on the MPC in Grid 1.2; two patterns and
a destination survived save/reopen.

## Timing and MIDI rules

- Playback follows host tempo and beat position. Each track's length and step
  duration are independent. A start in the middle of a song plays the next
  aligned step. A large locate releases notes and re-anchors to the new host
  position. A reported MPC loop continues the tracks' independent cycles across
  the wrap; notes and retriggers can continue across a reported loop.
- If the host omits its loop boundaries, a forward or backward jump exceeding
  `max(0.125 beats, 4 blocks)` is treated as a locate: held notes are released,
  skipped steps are not burst, and the tracks re-anchor. Smaller position jitter
  continues smoothly, so very short unreported loops are not guaranteed. Loop
  flags on this exact firmware still need a device check.
- A gate is a percentage of the track's step duration. For retriggers, each
  hit's gate is that percentage of the retrigger spacing. The next hit or a
  new note on the same track releases any previous note first. A rest leaves a
  longer gate alone; an explicit note-off releases it.
- New rolls specify a duration in track steps and a rate. Their velocity
  moves linearly from the step velocity to the chosen end velocity. A rest or
  a skipped condition does not interrupt the roll; the next sounding note or
  explicit note-off does. Legacy hit-count retriggers retain their old sound
  until a roll control is deliberately changed.
- Microtiming shifts a step by **-50% to +50% of that track's step duration**:
  negative is early, positive is late. The offset moves the whole retrigger
  group. A legacy hit-count retrigger is limited by the next nominal step;
  a duration-based roll can span rests. If two rows on
  a track land at exactly the same time, the later row wins. An early first
  step at song start plays at the start; a locate never plays a note in the past.
  Cycle conditions still refer to the step's own track cycle.
- Swing is global: **50%** is straight and **75%** delays alternating steps
  by half a step. It applies to each track's own step duration and is added to
  microtiming. If two shifted notes cross, they are sent in time order.
- An unset condition plays every cycle. A numbered switch creates a repeating
  four-cycle pattern for that step; the entire retrigger group follows it.
  Counting begins at cycle 1 of the track's own pattern. The period and offset
  popup fields also support a single cycle of up to 16, for example **2 of 4**.
  Changing either to a different value returns that step to the single-cycle
  condition; touching a numbered switch sets a four-cycle pattern again.
- Unset velocity and gate use the track defaults, and the inspector labels
  them `DEF`. Unset retrigger, spacing and condition are shown separately
  from explicitly entered values.
- Older projects may contain pitch bends from versions before microtiming.
  Those bends are retained and still affect the receiving MIDI channel;
  **RESET STEP** clears the selected step's legacy bend and optional values.
- The portable engine retains event offsets within a block, but the present
  ALSA adapter sends directly at the block start. At 44.1 kHz that can be up to
  roughly 2.9 ms early at 128 frames, or 5.8 ms if the host calls it in
  256-frame blocks, before downstream routing. Actual callback size and audible
  timing must be measured on this firmware.
- The MIDI input echo filter matches recently sent bytes for 40 ms. It cannot
  distinguish an identical real key press at the same instant or an echo whose
  channel/velocity the host has rewritten. Keep tracker output ports out of the
  tracker's own input routing wherever possible.

## Saving

The plugin saves the complete eight-track pattern set and track settings in a
versioned, checksummed VST state chunk when the MPC saves its project. The
format stores stable values rather than screen parameters. If a state is
restored while the host is playing, the tracker stays silent until the host is
stopped and started again. A bad or unsupported chunk is rejected without
partially replacing the current pattern. Eight slots are implemented; queued
switching is not. This version also reads the previous Grid version's
states, including its single-cycle conditions; the first prototype is a
separate plugin and has no pattern save. If an older Grid project has different
entry advances on different tracks, the setting for the track selected when
it was saved becomes the new global advance. A single pattern with no hardware
destination, scale or swing still uses the earlier TB3/TB4 state formats.
Eight-slot banks and hardware destinations use TB5; a non-default scale,
root or swing uses TB6. A duration-based roll uses TB7 for a single pattern or
TB8 for a bank. The new development build uses TB9 for shared-scale settings
and TBA/TBB when notes carry key-entry anchors. Earlier Grid versions cannot
open these newer formats, so retain a separate project copy while testing.

Desktop round-trip tests cover all eight slots, all 512 steps per slot and
corruption handling. On the MPC, two different slots, condition settings and
the Digitone destination survived saving and reopening a test project. The
other slots and the newer scale/swing state have not yet been checked on the
device. Stop playback before saving or loading a test project: this prototype
serializes the bank while holding the plugin's engine lock.

## Build and verify

Requirements: Python 3 with Pillow, a C compiler, Docker, and an Open MPC
checkout. The build was checked with Open MPC commit
`a409770a3b61402877ca384c97c40934104be2fe`. The small patch in
`mpc/vst2-loop.patch` passes cycle bounds and loss of host timing to the
engine; the build applies it to a copy and fails if the wrapper no longer
matches. It does not modify the checkout.

```sh
git clone https://github.com/open-mpc/mpc-vst-plugins.git /path/to/mpc-vst-plugins
git -C /path/to/mpc-vst-plugins checkout a409770a3b61402877ca384c97c40934104be2fe
python3 -m pip install Pillow
cd /path/to/MPCBoy/trackerboy
make test
MPC_VST=/path/to/mpc-vst-plugins make host-test
MPC_VST=/path/to/mpc-vst-plugins ./mpc/build.sh
python3 tests/test_skin.py
python3 mpc/stage.py
```

`mpc/build/trackerboy-grid.so` is the Gen1 armhf library. The build checks the
skin and prints the ELF architecture, highest required glibc version and
exported symbol. `TrackBoy-grid-mpc3.10.1.zip` contains a copyable
`johnny - VST - TrackBoy` plugin folder with `plugin.json`, the library and the
skin. The companion staging tar contains SHA-256 checksums.

Desktop tests cover transport/loops, per-track rates and wrapping, retriggers,
conditions, note cleanup, both views, host feedback, save/restore and editing.
The version 1.1.0 VST host, control and chunk round-trip test also passed on
the One with a fake ALSA library; it did not use MPC's project save or send
MIDI to hardware. A simulated host on the One using that verified fake MIDI
backend measured 6.4% worst p99 and 9.6% worst block of a 128-frame budget.
This does not include real MPC screen repaint or downstream MIDI routing, so
it is not a substitute for testing while playing the instrument. A separate
device test of eight full patterns measured roughly 1.5 ms average and 1.8 ms
maximum to serialize; the project host may introduce additional delays.

## Install and verify on MPC OS 3.10.1

The archives are staging only; creating them never modifies the MPC. With
**Enable Enhancements** and **External Plugin Support** enabled, copy the
`johnny - VST - TrackBoy` folder from `TrackBoy-grid-mpc3.10.1.zip` into the
existing `VST2 Plugins` folder at the root of the chosen drive. Keep
`plugin.json`, the `.so` and `Plugin Skins` together. This does not require
editing `MPC.settings`. Do not overwrite an existing folder without inspecting
it. Save your current work, restart MPC if needed to refresh its browser, and
insert **TrackBoy** on a plugin track.

1. Enable Track for the instance's single shared `Output` port (on ALSA client
   `TrackerBoy <id>`) in MIDI preferences and select it as the MIDI input of
   each downstream MPC instrument track. Separate the eight tracker lanes by
   MIDI channel (tracks 1–8 default to channels 1–8, configurable 1–16 per
   track), or choose a direct USB MIDI hardware destination per track. Avoid
   routing the shared output back into TrackBoy.
2. Enter notes on different rows and tracks; check the full-width grid, both
   popups, jog navigation, independent track lengths and rates, entry advance,
   Q-Link groups, mute, audition and follow. Check that MIDI note 0 is
   shown as C-2 and reaches the destination. Check MPC and Digitone routes.
3. Generate five Euclidean pulses in a 16-step test track with base note C3,
   check the notes are editable and undo restores the original. Try a roll,
   a velocity ramp and a four-cycle condition with 1, 2 and 3 enabled. Set a
   note early and late using bank A's fourth Q-Link.
   Check Stop, a loop, a locate and changing channel for hanging notes.
4. Put different notes in all eight pattern slots, save an MPC test project,
   stop playback, reopen it and verify every slot, destination and track setting.
   Check that loading never starts the pattern on its own.
5. Note any missed touches, slow redraw, MIDI timing, CPU spikes or save/reload
   mismatch. Device screen and real MIDI tests are still pending.

The existing card helper and firmware-specific recovery details are recorded
in `../tools/MPC-PLUGIN-RECOVERY.md`.

## Optional Native MPC Clip Mode (`mpc-clip-bridge`) — Experimental / Use at Your Own Risk

TrackBoy works standalone via ALSA MIDI out of the box (no firmware addin required).
If you also install the optional **`mpc-clip-bridge`** addin on a **Gen 1 MPC One running exact MPC OS `3.10.1.12`**, TrackBoy automatically detects `/run/mpc-ext.sock` and switches into **Native Clip Mode**:

- **Direct native multi-track clip mirror & editor:** Pattern 1 mirrors your Main/Sequence (`row 0`); Patterns 2–8 mirror Clip Matrix Rows 1–7 (`row 1..7`). TrackBoy automatically skips Audio tracks and its own host track.
- **Native features:** live polymetric `>` playhead cursor + Follow auto-paging, native per-track loop & Clip Matrix clip lengths (`Length`, 1–64 steps), pinned 1-column chords (up to 4 stacked voices per step, displayed inline e.g. `G4 C5 E5`, 80 ms chord-stacking window), `MPC DRUMS` scale (Bank A Pads A01–A16, `C1..D#2`), and one-tap `CLR STEP` on the main Grid bar.
- **Automatic fallback:** If `mpc-clip-bridge` is not installed, disabled, or running on a different firmware version, TrackBoy falls back cleanly to standard MIDI mode.

> **Disclaimer — Try at Your Own Risk:**
> `mpc-clip-bridge` is an unofficial, experimental `LD_PRELOAD` addin that hooks internal functions in `/usr/bin/MPC` via Developer Mode SSH. It is not affiliated with or supported by Akai Professional / inMusic. Always **back up your projects and SD card** before trying it. On any firmware other than exact `3.10.1.12` (or if any hook prologue mismatches), the bridge refuses to arm and stays inert. It includes an instant kill switch (`touch /data/mpc-addins/clip-bridge/disabled && systemctl restart acvs`) and a one-command uninstaller (`sh /data/mpc-addins/clip-bridge/uninstall.sh`).

### Building the Public 1-Tab Grid Edition vs. Full Private Build

Both builds share the exact same 512 VST parameter indices (`mpc/params.lock`), so projects stay compatible:

```sh
# Public 1-tab Grid build (GRID tab only — no PATTERN morph or RULES tabs)
TRACKERBOY_PUBLIC=1 MPC_VST=/path/to/mpc-vst-plugins ./mpc/build.sh
TRACKERBOY_PUBLIC=1 python3 tests/test_skin.py
TRACKERBOY_PUBLIC=1 python3 mpc/stage.py
# Produces: mpc/build/TrackBoy-public-mpc3.10.1.zip & TrackBoy-public-stage.tar.gz

# Full private 3-tab build (GRID + PATTERN + RULES, default)
MPC_VST=/path/to/mpc-vst-plugins ./mpc/build.sh
python3 tests/test_skin.py
python3 mpc/stage.py
# Produces: mpc/build/TrackBoy-grid-mpc3.10.1.zip & TrackBoy-grid-stage.tar.gz
```

## References

- [Open MPC build guide](https://open-mpc.github.io/build.html) and
  [release workflow](https://open-mpc.github.io/workflow.html)
- [Open MPC porting guide](https://github.com/open-mpc/mpc-vst-plugins/blob/main/docs/PORTING.md)
- [MIDI transport and timing](https://github.com/open-mpc/mpc-vst-plugins/blob/main/docs/MIDI_TIMING.md)
- [Skin Studio](https://github.com/open-mpc/mpc-vst-plugins/blob/main/docs/SKIN_STUDIO.md)
- [Renoise pattern editor](https://tutorials.renoise.com/wiki/Pattern_Editor)
- [Akai MPC note mapping](https://cdn.inmusicbrands.com/akai/M22DPDC17/MPC%20Software%20-%20User%20Guide%20-%20v2.11.7.pdf)
- [Akai MPC Plugin SDK](https://github.com/inmusic-software/mpc-plugin-builder-sdk)


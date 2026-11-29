# TrackerBoy Keyboard for Mac

A small companion for MPC Remote Screen Viewer. On the MPC, set the track that
hosts TrackerBoy Grid to MIDI Input **REMOTE**. Keep the Mac's existing Akai
network MIDI connection active. Enable TrackerBoy Keyboard, then bring Remote
Screen Viewer to the front with TrackerBoy's grid visible.

- `AWSEDFTGYHUJKOL`: chromatic notes, starting at C3 on A.
- `Z` / `X`: down / up an octave.
- Arrow keys: move between tracks and rows.
- Shift-Up / Shift-Down: extend or shrink a selection, like Shift-jog.
- Option-Up / Option-Down: raise / lower the selected notes (using the scale).
- Shift-click another step in the selected track: select the range between them.
- Command-click steps in the selected track: add or remove individual steps.
- Return / Enter: open the selected step. Escape closes the open panel.
- Delete / Backspace: clear the selected steps.
- Command-A: select all 64 steps in the current track.
- Command-X: cut the selection. Command-C / Command-V: copy / paste it.
- Command-Z / Shift-Command-Z: undo / redo a MIDI-mode grid edit.

The Grid's SELECT switch lights while active: tap it, then tap steps to add or
remove them. Tap SELECT again to leave the selection in place for editing.
Changing track or pattern turns SELECT off and clears the previous selection.
An ordinary click or jog with SELECT off returns to a single step. Copy and cut
retain the spacing between selected steps; pasting leaves the gaps untouched.
In native clip mode use the MPC's own Undo/Redo for clip changes. The bridge
does not expose those commands to the helper. Space is not assigned to transport.
If a native edit would overwrite voices that cannot be represented in the grid,
TrackBoy leaves the clip unchanged and shows `NATIVE EDIT UNSAFE - CHECK CLIP`.

Return, Escape and keyboard undo/redo require Grid 1.9.4 and Keyboard 0.3.0.
In Grid 1.9.4, Shift-Up and Shift-Down also work with the Step dock open.
Grid 1.9.5 also accepts navigation, copy/paste, clear and undo/redo with the
Step dock open. Arrow navigation covers all 64 rows of the track, like jog.

Individual selection and the new shortcuts require the matching TrackBoy build
and Keyboard 0.4.0. The selection is confined to one track.
The arrow and editing shortcuts require Grid 1.7.3 or later. The note keys
work with the installed Grid 1.7.0. Note entry and audition follow the same
settings as a MIDI keyboard. Changes are undoable on TrackerBoy.

The helper requests macOS **Input Monitoring** because it must receive keys
while another app has focus. A listen-only keyboard event tap receives system
key events; the helper sends mapped keys only while enabled and the Remote
Screen Viewer is the frontmost application. It does not log keystrokes. The
viewer still receives those keystrokes, so disable the helper from its window
or `TB` menu when using text fields or other MPC screens. Closing or disabling
the helper, or switching away from the viewer, releases held keys.

Enable Input Monitoring in System Settings if asked; macOS may ask again after
the locally built app is rebuilt. The `TB` menu also offers Quit. Use a single
Akai Network - MIDI destination; the helper refuses an unavailable or
ambiguous destination. MIDI channel 1 carries the notes and control gestures.
The MPC track's MIDI input channel must accept channel 1.

Build the local macOS app with `./build.sh`. It creates
`build/TrackerBoy Keyboard.app` in this directory; it does not install files
outside the project. For a small headless mapping test, compile
`keyboard_core.c` with `test_keyboard.c` and run the resulting executable.

# TrackerBoy Keyboard for Mac

A small companion for MPC Remote Screen Viewer. On the MPC, set the track that
hosts TrackerBoy Grid to MIDI Input **REMOTE**. Keep the Mac's existing Akai
network MIDI connection active. Enable TrackerBoy Keyboard, then bring Remote
Screen Viewer to the front with TrackerBoy's grid visible.

- `AWSEDFTGYHUJKOL`: chromatic notes, starting at C3 on A.
- `Z` / `X`: down / up an octave.
- Arrow keys: move between tracks and rows.
- Shift-Up / Shift-Down: raise / lower the selected note (using its scale).
- Shift-click another step in the selected track: select the range between them.
- Return / Enter: open the selected step. Escape closes the open panel.
- Delete / Backspace: clear the selected step.
- Command-C / Command-V: copy / paste the selected step or the current range.
- Command-Z / Shift-Command-Z: undo / redo a grid edit.

Return, Escape and keyboard undo/redo require Grid 1.9.4 and Keyboard 0.3.0.
In Grid 1.9.4, Shift-Up and Shift-Down also work with the Step dock open.
Grid 1.9.5 also accepts navigation, copy/paste, clear and undo/redo with the
Step dock open. Arrow navigation covers all 64 rows of the track, like jog.

Shift-click requires Grid 1.8.1 or later and the updated keyboard helper.
Shift-arrow pitch editing requires Grid 1.8.2 or later and the same helper. The
selection is confined to one track; an ordinary click selects a single step.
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

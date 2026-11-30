#!/usr/bin/env python3
"""Stable VST parameter indices and a compact tracker skin for the MPC One."""
import json
from pathlib import Path

HERE = Path(__file__).resolve().parent

# Existing keys stay in their original order: MPC automation binds by index.
params = [
    {"key": "reserved", "name": "Reserved", "min": 0, "max": 1, "default": 0},
    {"key": "pitch", "name": "Pitch", "min": 0, "max": 127, "default": 60, "display": "int", "dynamic_display": True},
    {"key": "velocity", "name": "Velocity", "min": 1, "max": 127, "default": 100, "display": "int", "dynamic_display": True},
    {"key": "gate", "name": "Gate", "min": 1, "max": 162, "default": 80, "display": "int", "dynamic_display": True},
    {"key": "bend", "name": "Bend", "min": -200, "max": 200, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "channel", "name": "MIDI Channel", "min": 1, "max": 16, "default": 1, "display": "int"},
    {"key": "advance", "name": "Global Entry Advance", "min": 0, "max": 16, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "mute", "name": "Mute", "options": ["Off", "On"], "default": "Off"},
    {"key": "audition", "name": "Audition", "options": ["Off", "On"], "default": "Off"},
    {"key": "clear", "name": "Rest", "momentary": True},
    {"key": "off", "name": "Note Off", "momentary": True},
    {"key": "selected", "name": "Selection", "display": "string"},
    {"key": "port_status", "name": "MIDI", "display": "string"},
]

def arrows(target):
    for side, delta in (("prev", -1), ("next", 1)):
        params.append({"key": f"{target}_{side}", "name": f"{target} {side}",
                       "momentary": True, "step_of": target, "step_delta": delta})

for target in ("channel", "advance"):
    arrows(target)
for i in range(1, 9):
    params.append({"key": f"head_{i}", "name": f"Track {i}", "display": "string"})
for i in range(1, 129):
    params.append({"key": f"cell_{i}", "name": f"Cell {i}", "display": "string"})

# New parameters are appended. 0 is an explicit "not set" for hits/rate/condition.
params += [
    {"key": "hits", "name": "Retrigger Hits", "min": 0, "max": 8, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "rate", "name": "Retrigger Rate", "min": 0, "max": 6, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "period", "name": "Cycle Period", "min": 0, "max": 16, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "offset", "name": "Cycle Offset", "min": 0, "max": 16, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "length", "name": "Pattern Length", "min": 1, "max": 128, "default": 16, "display": "int"},
    {"key": "division", "name": "Step Duration", "min": 0, "max": 6, "default": 3, "display": "int", "dynamic_display": True},
    {"key": "default_vel", "name": "Default Velocity", "min": 1, "max": 127, "default": 100, "display": "int"},
    {"key": "default_gate", "name": "Default Gate", "min": 1, "max": 162, "default": 80, "display": "int", "dynamic_display": True},
    {"key": "bend_range", "name": "Bend Range", "min": 1, "max": 24, "default": 2, "display": "int"},
    {"key": "page", "name": "Rows", "min": 0, "max": 7, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "follow", "name": "Follow", "options": ["Off", "On"], "default": "Off"},
    {"key": "view", "name": "Tracks", "options": ["Eight", "Four"], "default": "Eight"},
    {"key": "group", "name": "Track Group", "min": 0, "max": 3, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "track_select", "name": "Selected Track", "min": 1, "max": 8, "default": 1, "display": "int"},
]
for target in ("length", "division", "default_vel", "default_gate", "bend_range", "page", "group", "track_select"):
    arrows(target)
for key, name in (("defaults", "Reset Step Values"), ("undo", "Undo"), ("redo", "Redo"),
                  ("copy_step", "Copy Step"), ("paste_step", "Paste Step"),
                  ("copy_track", "Copy Track"), ("paste_track", "Paste Track"),
                  ("clear_track", "Clear Track"), ("step_down", "Step Down"), ("step_up", "Step Up"),
                  ("track_down", "Track Down"), ("track_up", "Track Up")):
    params.append({"key": key, "name": name, "momentary": True})
for i in range(1, 17):
    params.append({"key": f"row_{i}", "name": f"Row {i}", "display": "string"})
for i in range(1, 5):
    params.append({"key": f"widehead_{i}", "name": f"Wide Track {i}", "display": "string"})
for i in range(1, 65):
    params.append({"key": f"wide_{i}", "name": f"Wide Cell {i}", "display": "string"})
# Append new controls so existing projects keep their original VST indices.
for direction in ("up", "down", "left", "right"):
    params.append({"key": f"nav_{direction}", "name": f"Cursor {direction.title()}", "momentary": True})
for i in range(1, 5):
    params.append({"key": f"cycle_{i}", "name": f"Cycle {i}", "options": ["Off", "On"], "default": "On"})
params.append({"key": "timing", "name": "Microtiming", "min": -50, "max": 50,
               "default": 0, "display": "int", "dynamic_display": True})
params.append({"key": "pattern", "name": "Pattern", "min": 1, "max": 8,
               "default": 1, "display": "int", "dynamic_display": True})
arrows("pattern")
for i in range(1, 5):
    params.append({"key": f"cycle_btn_{i}", "name": f"Toggle Cycle {i}", "momentary": True})
params.append({"key": "destination", "name": "MIDI Destination", "min": 0, "max": 25,
               "default": 0, "display": "int", "dynamic_display": True})
arrows("destination")
params += [
    {"key": "scale", "name": "Note Scale", "min": 0, "max": 7, "default": 0,
     "display": "int", "dynamic_display": True, "qlink_ticks": 2},
    {"key": "root", "name": "Scale Root", "min": 0, "max": 11, "default": 0,
     "display": "int", "dynamic_display": True, "qlink_ticks": 2},
    {"key": "swing", "name": "Swing Global", "min": 50, "max": 75, "default": 50,
     "display": "int", "dynamic_display": True},
]
for target in ("scale", "root", "swing"):
    arrows(target)
# New UI and editing controls are appended so existing projects retain all
# of their parameter indices. The generated notes themselves live in the
# normal pattern state; generator settings are a per-track editing convenience.
params += [
    {"key": "ui_mode", "name": "Editor View", "options": ["Grid", "Step", "Track"], "default": "Grid"},
    {"key": "popup_step", "name": "Step Popup", "options": ["Off", "On"], "default": "Off"},
    {"key": "popup_track", "name": "Track Popup", "options": ["Off", "On"], "default": "Off"},
    {"key": "popup_close", "name": "Close Popup", "momentary": True},
    {"key": "row_cursor", "name": "Cursor Row", "min": 0, "max": 127, "default": 0,
     "display": "int", "dynamic_display": True, "nudge_pct": 3},
    {"key": "advance_mode", "name": "Entry Mode", "options": ["Hold", "Advance"], "default": "Hold"},
    {"key": "advance_by", "name": "Advance By", "min": 1, "max": 16, "default": 1, "display": "int"},
    {"key": "eu_pulses", "name": "Euclid Pulses", "min": 0, "max": 128, "default": 4, "display": "int"},
    {"key": "eu_rotate", "name": "Euclid Rotate", "min": 0, "max": 127, "default": 0, "display": "int"},
    {"key": "eu_note", "name": "Euclid Base Note", "min": 0, "max": 127, "default": 60,
     "display": "int", "dynamic_display": True},
    {"key": "eu_velocity", "name": "Euclid Velocity", "min": 1, "max": 127, "default": 100, "display": "int"},
    {"key": "eu_generate", "name": "Generate Euclid", "momentary": True},
    {"key": "roll_length", "name": "Roll Length", "min": 0, "max": 64, "default": 0,
     "display": "int", "dynamic_display": True},
    {"key": "roll_end_velocity", "name": "Roll End Velocity", "min": 1, "max": 127, "default": 100,
     "display": "int", "dynamic_display": True},
]
for target in ("advance_by", "eu_pulses", "eu_rotate", "eu_note", "eu_velocity", "roll_length", "roll_end_velocity", "rate", "period", "pitch", "velocity", "gate", "timing"):
    arrows(target)
arrows("offset")
params.append({"key": "key_scope", "name": "Scale Scope", "options": ["Track", "Global"], "default": "Track"})
params.append({"key": "input_scale", "name": "Apply Scale to Notes", "options": ["Off", "On"], "default": "Off"})
params += [
    {"key": "copy_pattern", "name": "Copy Pattern", "momentary": True},
    {"key": "paste_pattern", "name": "Paste Pattern", "momentary": True},
    {"key": "velocity_mode", "name": "Track Velocity Mode", "options": ["REC", "SCALE", "FIXED"], "default": "REC"},
    {"key": "velocity_scale", "name": "Track Velocity Scale", "min": 1, "max": 200, "default": 100, "display": "int", "dynamic_display": True},
    {"key": "velocity_fixed", "name": "Track Fixed Velocity", "min": 1, "max": 127, "default": 100, "display": "int"},
]
for target in ("velocity_scale", "velocity_fixed"):
    arrows(target)
params += [
    {"key": "track_page", "name": "Track Popup Page", "options": ["TRACK", "TOOLS"], "default": "TRACK"},
    {"key": "screen_mode", "name": "Screen Visibility", "options": ["Grid", "Step", "Track", "Tools"], "default": "Grid"},
    {"key": "bridge_missing", "name": "Bridge Missing", "options": ["Off", "On"], "default": "Off"},
    {"key": "eu_layer", "name": "Euclid Mode", "options": ["Over", "Layer"], "default": "Over"},
    {"key": "select_mode", "name": "SELECT", "options": ["Off", "On"], "default": "Off"},
    {"key": "bridge_mode", "name": "Mode", "options": ["Native", "MIDI"], "default": "Native"},
]
locked = (HERE / "params.lock").read_text().splitlines()
if [p["key"] for p in params][:len(locked)] != locked:
    raise SystemExit("Existing VST parameter indices changed; append new parameters instead")
(HERE / "params.json").write_text(json.dumps(params, indent=2) + "\n")

layout = [
    "theme_bg=0d0e12", "theme_panel=121317", "theme_ink=e8ebf2", "theme_ink_dim=858b99",
    "theme_accent=c89ef7", "theme_accent_hi=d8b9f8", "theme_lcd=08090c", "theme_line=2b2e38",
    "theme_seg_active=43305c", "theme_seg_active_tx=f4eefa", "theme_box=08090c",
    "theme_btn_bg=1d1f26", "theme_btn_text=e8ebf2", "theme_tile_on=45315e", "",
]


def popup_fields(mode, fields, gate=None):
    condition = f' gate={gate}' if gate else ''
    for x, y, width, label, key in fields:
        size = {"destination": 18, "scale": 17}.get(key, 22)
        layout.append(f'text cx={x} cy={y-29} label="{label}" size=1.65 color=a6abb8 when=screen_mode:{mode}{condition}')
        layout.append(f'stepper cx={x} cy={y} w={width} h=36 label="" key={key} tsize={size} tcolor=edf0f7 when=screen_mode:{mode}{condition}')


def popup_buttons(mode, y, buttons):
    for x, width, label, key in buttons:
        layout.append(f'button cx={x} cy={y} w={width} h=40 label="{label}" key={key} when=screen_mode:{mode}')


def popup_switches(mode, switches):
    for x, y, width, label, key in switches:
        layout.append(f'text cx={x} cy={y-29} label="{label}" size=1.65 color=a6abb8 when=screen_mode:{mode}')
        layout.append(f'enum_h cx={x} cy={y} sw={width} sh=36 label="" key={key} when=screen_mode:{mode}')


def grid_popups():
    # Layout coordinates include the MPC host's 86 px header. The top ten
    # rows remain visible above Step, and tracks 1–3 beside Track and Tools.
    layout.extend([
        'frame x=16 y=398 w=1248 h=302 title="Step edit" when=screen_mode:Step',
        'readout cx=1037 cy=421 w=184 h=28 label="" key=selected box=0 tsize=21 tcolor=edf0f7 when=screen_mode:Step',
        'button cx=1202 cy=421 w=88 h=36 label="CLOSE" key=popup_close when=screen_mode:Step',
        'text cx=1054 cy=526 label="Play on track cycles" size=1.3 color=a6abb8 when=screen_mode:Step',
    ])
    popup_fields("Step", (
        (130, 491, 190, "Pitch", "pitch"), (341, 491, 190, "Velocity", "velocity"),
        (130, 560, 190, "Gate", "gate"), (341, 560, 190, "Microtiming", "timing"),
        (564, 491, 170, "Roll length", "roll_length"), (752, 491, 170, "Division", "rate"),
        (564, 560, 170, "End velocity", "roll_end_velocity"),
        (967, 491, 166, "Cycle period", "period"), (1154, 491, 166, "Offset", "offset"),
    ))
    popup_buttons("Step", 560, ((924 + i*87, 70, str(i+1), f"cycle_btn_{i+1}") for i in range(4)))
    popup_buttons("Step", 656, (
        (92, 120, "REST", "clear"), (229, 130, "NOTE OFF", "off"),
        (379, 148, "RESET STEP", "defaults"), (1004, 136, "SEMI -1", "step_down"),
        (1161, 136, "SEMI +1", "step_up"),
    ))

    for mode in ("Track", "Tools"):
        layout.extend([
            f'frame x=519 y=96 w=745 h=600 title="Track inspector" when=screen_mode:{mode}',
            f'text cx=942 cy=120 label="Track" size=1.4 color=c4c8d4 when=screen_mode:{mode}',
            f'stepper cx=1053 cy=120 w=151 h=36 label="" key=track_select tsize=19 tcolor=edf0f7 when=screen_mode:{mode}',
            f'button cx=1201 cy=120 w=88 h=36 label="CLOSE" key=popup_close when=screen_mode:{mode}',
            f'enum_h cx=685 cy=173 sw=130 sh=36 label="" key=track_page when=screen_mode:{mode}',
        ])
        popup_buttons(mode, 641, ((1067, 110, "TRANSP -1", "track_down"), (1186, 110, "TRANSP +1", "track_up")))

    popup_fields("Track", (
        (914, 266, 326, "Destination", "destination"), (1155, 266, 147, "Channel", "channel"),
        (623, 363, 152, "Length", "length"), (800, 363, 152, "Step rate", "division"),
        (980, 363, 152, "Default gate", "default_gate"), (1158, 363, 152, "Default velocity", "default_vel"),
        (926, 459, 166, "Scale", "velocity_scale"), (1148, 459, 174, "Fixed velocity", "velocity_fixed"),
    ))
    popup_switches("Track", (
        (647, 459, 69, "Mode", "velocity_mode"), (660, 538, 61, "Mute", "mute"),
        (900, 538, 61, "Audition", "audition"),
    ))
    popup_buttons("Track", 641, (
        (588, 109, "COPY TRACK", "copy_track"), (707, 115, "PASTE TRACK", "paste_track"),
    ))
    # The grid and inspector share one sprite for this button.
    layout.append('button cx=855 cy=641 w=155 h=42 label="CLEAR TRACK" key=clear_track when=screen_mode:Track')

    popup_fields("Tools", (
        (643, 252, 195, "Scale", "scale"), (812, 252, 130, "Root", "root"),
        (981, 252, 150, "Swing / global", "swing"), (1158, 252, 150, "Length", "length"),
        (626, 349, 151, "Pulses", "eu_pulses"), (803, 349, 151, "Rotate", "eu_rotate"),
        (980, 349, 151, "Base note", "eu_note"), (1157, 349, 151, "Velocity", "eu_velocity"),
    ))
    popup_switches("Tools", (
        (621, 478, 68, "Scale scope", "key_scope"), (809, 478, 64, "Scale notes", "input_scale"),
        (1001, 478, 64, "Follow", "follow"),
        (621, 558, 68, "Euclid mode", "eu_layer"), (809, 558, 68, "Mode", "bridge_mode"),
    ))
    popup_buttons("Tools", 478, ((1159, 150, "GENERATE", "eu_generate"),))
    popup_buttons("Tools", 641, (
        (630, 144, "COPY PAT", "copy_pattern"), (799, 144, "PASTE PAT", "paste_pattern"),
    ))


def grid_tab():
    layout.extend([
        "[tab GRID]",
        'text cx=119 cy=99 label="TrackBoy" size=1.55 color=eef0f6',
        'text cx=535 cy=99 label="- / + Timing   R Roll   C Cycle" size=1.1 color=a6abb8',
        'text cx=1029 cy=99 label="H Hardware   M Mute" size=1.1 color=a6abb8',
        'list x=72 y=116 w=1192 h=25 cols=8 rows=1 th=25 gap=2 key=head tsize=21 tcolor=edeff5 talign=center tx=2 ttw=140 when=screen_mode:Grid',
        'list x=72 y=146 w=1192 h=399 cols=8 rows=16 th=24 gap=1 key=cell tsize=18 tcolor=d9dde6 tfont=Roboto tweight=regular talign=left tx=8 ttw=136 when=screen_mode:Grid',
    ])
    for row in range(16):
        colour = "eef0f6" if row % 4 == 0 else "7c8291"
        layout.append(f'readout cx=40 cy={158 + row * 25} w=48 h=22 label="" key=row_{row+1} box=0 tsize=19 tcolor={colour} tfont=Roboto tweight=regular')
    layout.extend([
        'readout cx=98 cy=559 w=156 h=22 label="" key=selected box=0 tsize=18 tcolor=edf0f7',
        'readout cx=358 cy=559 w=348 h=22 label="" key=port_status box=0 tsize=16 tcolor=a6abb8',
        'stepper cx=260 cy=590 w=300 h=36 label="" key=destination tsize=16 tcolor=edf0f7 when=screen_mode:Grid',
        'stepper cx=474 cy=590 w=116 h=36 label="" key=channel tsize=16 tcolor=edf0f7 when=screen_mode:Grid',
    ])
    for i, (label, key) in enumerate((("NOTE", "pitch"), ("VEL", "velocity"), ("GATE", "gate"),
                                      ("TIMING", "timing"), ("ROLL", "roll_length"), ("CYCLE", "period"))):
        x = 622 + i * 112
        layout.append(f'text cx={x} cy=559 label="{label}" size=1.12 color=b8becb')
        layout.append(f'readout cx={x} cy=587 w=104 h=26 label="" key={key} box=0 tsize=19 tcolor=f1f3f8 when=screen_mode:Grid')
    for x, width, label, key in ((47, 62, "COPY", "copy_step"), (114, 64, "PASTE", "paste_step"),
                                  (180, 58, "UNDO", "undo"), (242, 58, "REDO", "redo"),
                                  (319, 88, "CLR STEP", "clear"),
                                  (419, 88, "CLR TRK", "clear_track"),
                                  (519, 88, "SELECT", "select_mode")):
        layout.append(f'button cx={x} cy=652 w={width} h=42 label="{label}" key={key} when=screen_mode:Grid')
    layout.extend([
        'text cx=670 cy=620 label="ENTRY" size=1.1 color=a6abb8',
        'enum_h cx=670 cy=652 sw=60 sh=42 key=advance_mode label="" when=screen_mode:Grid',
        'text cx=795 cy=620 label="BY" size=1.1 color=a6abb8',
        'stepper cx=795 cy=652 w=110 h=36 label="" key=advance_by tsize=19 tcolor=edf0f7 when=screen_mode:Grid',
        'text cx=920 cy=620 label="ROWS" size=1.1 color=a6abb8',
        'stepper cx=920 cy=652 w=128 h=36 label="" key=page tsize=17 tcolor=edf0f7 when=screen_mode:Grid',
        'text cx=1056 cy=620 label="TRACKS" size=1.1 color=a6abb8',
        'stepper cx=1056 cy=652 w=132 h=36 label="" key=group tsize=17 tcolor=edf0f7 when=screen_mode:Grid',
        'text cx=1194 cy=620 label="PATTERN" size=1.1 color=a6abb8',
        'stepper cx=1194 cy=652 w=132 h=36 label="" key=pattern tsize=17 tcolor=edf0f7 when=screen_mode:Grid',
    ])
    grid_popups()
    # Q-Link columns (4 keys each, top to bottom): step note values | step roll + cycle | track setup | Euclid.
    # channel, destination, swing and advance_by stay on their on-screen steppers.
    keys = ["pitch", "velocity", "gate", "timing",
            "roll_length", "rate", "roll_end_velocity", "period",
            "length", "division", "scale", "root",
            "eu_pulses", "eu_rotate", "eu_note", "eu_velocity"]
    layout.append('qlinks "GRID" = ' + ",".join(keys))


def guide_tab():
    layout.extend(["", "[tab GUIDE]"])
    touch = (
        ("Tap track header", "Select a track"),
        ("Double-tap track header", "Open Track / Tools"),
        ("Tap a step", "Select a step"),
        ("Double-tap step", "Open step editor"),
        ("SELECT on + tap", "Add / remove steps"),
        ("Shift + jog", "Select a range"),
        ("Bottom step fields", "Edit selected steps"),
        ("CLR STEP", "Clear selected steps"),
        ("CLR TRK", "Clear current track"),
        ("HOLD / ADVANCE", "Hold / move on entry"),
        ("GENERATE", "Euclid fill; undo restores"),
    )
    keyboard = (
        ("Arrows", "Move track / row"),
        ("Shift-click", "Select range in track"),
        ("Cmd-click", "Toggle a step"),
        ("Cmd-A", "Select all 128 steps"),
        ("Shift-Up / Down", "Extend / shrink selection"),
        ("Option-Up / Down", "Transpose selected notes"),
        ("Return / Escape", "Open step / close panel"),
        ("Delete / Backspace", "Clear selected steps"),
        ("Cmd-C / X / V", "Copy / cut / paste"),
        ("Cmd-Z / Shift-Cmd-Z", "Undo / redo (MIDI mode)"),
        ("AWSEDFTGYHUJKOL", "Notes, C3 on A"),
        ("Z / X", "Octave down / up"),
    )
    for x, y, rows, colour in ((40, 112, touch, "cda9f4"), (650, 128, keyboard, "85e8d0")):
        for i, (key, meaning) in enumerate(rows):
            cy = y + i * (31 if x == 40 else 29) + 86
            layout.append(f'text cx={x} cy={cy} label="{key}" size=3 color={colour}')
            layout.append(f'text cx={x + (228 if x == 40 else 265)} cy={cy} label="{meaning}" size=3 color=edf0f7')
    layout.extend([
        'text cx=40 cy=557 label="SELECT resets on track or pattern change." size=2.5 color=a6abb8',
        'text cx=650 cy=189 label="Set track input to REMOTE; bring Remote Screen Viewer forward." size=2.3 color=a6abb8',
        'text cx=42 cy=648 label="Use the MPC\'s own Undo / Redo for native clip edits." size=3 color=edf0f7',
        'qlinks "GUIDE" = -',
    ])


grid_tab()
guide_tab()
(HERE / "layout.conf").write_text("\n".join(layout) + "\n")

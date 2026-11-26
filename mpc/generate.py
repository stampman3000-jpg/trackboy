#!/usr/bin/env python3
"""Stable VST parameter indices and a compact tracker skin for the MPC One."""
import json
import os
from pathlib import Path

HERE = Path(__file__).resolve().parent
PUBLIC = os.environ.get("TRACKERBOY_PUBLIC", "0") in ("1", "true", "TRUE", "yes")

# Existing keys stay in their original order: MPC automation binds by index.
params = [
    {"key": "reserved", "name": "Reserved", "min": 0, "max": 1, "default": 0},
    {"key": "pitch", "name": "Pitch", "min": 0, "max": 127, "default": 60, "display": "int", "dynamic_display": True},
    {"key": "velocity", "name": "Velocity", "min": 1, "max": 127, "default": 100, "display": "int", "dynamic_display": True},
    {"key": "gate", "name": "Gate", "min": 1, "max": 200, "default": 80, "display": "int", "dynamic_display": True},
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
    {"key": "length", "name": "Pattern Length", "min": 1, "max": 64, "default": 16, "display": "int"},
    {"key": "division", "name": "Step Duration", "min": 0, "max": 6, "default": 3, "display": "int", "dynamic_display": True},
    {"key": "default_vel", "name": "Default Velocity", "min": 1, "max": 127, "default": 100, "display": "int"},
    {"key": "default_gate", "name": "Default Gate", "min": 1, "max": 200, "default": 80, "display": "int"},
    {"key": "bend_range", "name": "Bend Range", "min": 1, "max": 24, "default": 2, "display": "int"},
    {"key": "page", "name": "Rows", "min": 0, "max": 3, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "follow", "name": "Follow", "options": ["Off", "On"], "default": "Off"},
    {"key": "view", "name": "Tracks", "options": ["Eight", "Four"], "default": "Eight"},
    {"key": "group", "name": "Track Group", "min": 0, "max": 1, "default": 0, "display": "int", "dynamic_display": True},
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
    {"key": "row_cursor", "name": "Cursor Row", "min": 0, "max": 63, "default": 0,
     "display": "int", "dynamic_display": True, "nudge_pct": 3},
    {"key": "advance_mode", "name": "Entry Mode", "options": ["Hold", "Advance"], "default": "Hold"},
    {"key": "advance_by", "name": "Advance By", "min": 1, "max": 16, "default": 1, "display": "int"},
    {"key": "eu_pulses", "name": "Euclid Pulses", "min": 0, "max": 64, "default": 4, "display": "int"},
    {"key": "eu_rotate", "name": "Euclid Rotate", "min": 0, "max": 63, "default": 0, "display": "int"},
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
    {"key": "launch_target", "name": "Target Pattern", "min": 1, "max": 8, "default": 2, "display": "int"},
    {"key": "launch_mode", "name": "Pattern Transition", "options": ["Instant", "End Bar", "Morph"], "default": "Instant"},
    {"key": "launch_bars", "name": "Morph Bars", "options": ["1", "2", "4", "8"], "default": "1"},
    {"key": "launch_seed", "name": "Morph Seed", "min": 1, "max": 255, "default": 1, "display": "int"},
    {"key": "launch_go", "name": "Launch Pattern", "momentary": True},
    {"key": "launch_cancel", "name": "Cancel Transition", "momentary": True},
    {"key": "launch_shuffle", "name": "New Seed", "momentary": True},
    {"key": "launch_status", "name": "Transition Status", "display": "string"},
]
for target in ("launch_target", "launch_seed"):
    arrows(target)
params += [
    {"key": "track_page", "name": "Track Popup Page", "options": ["TRACK", "TOOLS"], "default": "TRACK"},
    {"key": "screen_mode", "name": "Screen Visibility", "options": ["Grid", "Step", "Track", "Tools"], "default": "Grid"},
]
# Rule controls are appended; the existing parameter indices are sacred.
params += [
    {"key": "rule_page", "name": "Rule Page", "min": 0, "max": 1, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "rule_slot", "name": "Selected Rule", "min": 1, "max": 16, "default": 1, "display": "int"},
    {"key": "rule_view", "name": "Rule Controls", "options": ["Rule", "When", "Range"], "default": "Rule"},
    {"key": "rule_enabled", "name": "Rule Enabled", "options": ["Off", "On"], "default": "Off"},
    {"key": "rule_action", "name": "Rule Action", "min": 0, "max": 6, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "rule_source", "name": "Rule Source Track", "min": 1, "max": 8, "default": 1, "display": "int"},
    {"key": "rule_target", "name": "Rule Target Track", "min": 1, "max": 8, "default": 1, "display": "int"},
    {"key": "rule_amount", "name": "Rule Amount", "min": 0, "max": 100, "default": 0, "display": "int"},
    {"key": "rule_chance", "name": "Rule Chance", "min": 0, "max": 100, "default": 100, "display": "int"},
    {"key": "rule_interval", "name": "Rule Interval", "min": -127, "max": 127, "default": 0, "display": "int"},
    {"key": "rule_int_unit", "name": "Interval Unit", "min": 0, "max": 1, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "rule_pitch", "name": "Rule Pitch Mode", "min": 0, "max": 1, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "rule_contour", "name": "Contour Direction", "min": 0, "max": 1, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "rule_every", "name": "Rule Every", "min": 1, "max": 64, "default": 1, "display": "int"},
    {"key": "rule_every_unit", "name": "Every Unit", "min": 0, "max": 6, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "rule_for", "name": "Rule Duration", "min": 1, "max": 64, "default": 1, "display": "int"},
    {"key": "rule_for_unit", "name": "Duration Unit", "min": 0, "max": 6, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "rule_offset", "name": "Rule Offset", "min": 0, "max": 64, "default": 0, "display": "int"},
    {"key": "rule_offset_unit", "name": "Offset Unit", "min": 0, "max": 6, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "rule_clock", "name": "Rule Step Clock", "min": 1, "max": 8, "default": 1, "display": "int"},
    {"key": "rule_apply", "name": "Apply Rule Edit", "min": 0, "max": 2, "default": 2, "display": "int", "dynamic_display": True},
    {"key": "rule_source_mode", "name": "Source Mode", "min": 0, "max": 1, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "rule_seed", "name": "Rule Seed", "min": 1, "max": 65535, "default": 1, "display": "int"},
    {"key": "rule_vary", "name": "Rule Variation", "min": 0, "max": 1, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "rule_vary_every", "name": "Variation Every", "min": 1, "max": 64, "default": 1, "display": "int"},
    {"key": "rule_vary_unit", "name": "Variation Unit", "min": 0, "max": 6, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "rule_low", "name": "Lowest Rule Note", "min": 0, "max": 127, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "rule_high", "name": "Highest Rule Note", "min": 0, "max": 127, "default": 127, "display": "int", "dynamic_display": True},
    {"key": "rule_status", "name": "Rule Status", "display": "string"},
]
for i in range(1, 9):
    params.append({"key": f"ruleline_{i}", "name": f"Rule Line {i}", "display": "string"})
for target in ("rule_page", "rule_slot", "rule_source", "rule_target", "rule_action", "rule_amount", "rule_chance",
               "rule_interval", "rule_int_unit", "rule_pitch", "rule_contour", "rule_seed", "rule_every", "rule_every_unit",
               "rule_for", "rule_for_unit", "rule_offset", "rule_offset_unit", "rule_clock", "rule_apply", "rule_source_mode",
               "rule_vary", "rule_vary_every", "rule_vary_unit", "rule_low", "rule_high"):
    arrows(target)
for i in range(9, 41):
    params.append({"key": f"ruleline_{i}", "name": f"Rule Cell {i}", "display": "string"})
params += [
    {"key": "rule_groove_amount", "name": "Avoid or Lock", "min": -100, "max": 100, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "rule_reach", "name": "Rule Reach", "min": 0, "max": 8, "default": 1, "display": "int"},
    {"key": "rule_reach_unit", "name": "Reach Unit", "min": 0, "max": 2, "default": 0, "display": "int", "dynamic_display": True},
    {"key": "rule_direction", "name": "Timing Direction", "min": 0, "max": 2, "default": 0, "display": "int", "dynamic_display": True},
]
for target in ("rule_groove_amount", "rule_reach", "rule_reach_unit", "rule_direction"):
    arrows(target)
params += [
    {"key": "rule_summary", "name": "Rule Summary", "display": "string"},
    {"key": "rule_schedule", "name": "Rule Schedule", "display": "string"},
    {"key": "rule_panel_status", "name": "Rule Panel Status", "display": "string"},
    {"key": "rule_lamp", "name": "Rule Lamp", "min": 0, "max": 4, "default": 0, "display": "int"},
    {"key": "rule_groove_view", "name": "Avoid / Lock Visible", "options": ["Off", "On", "Hidden"], "default": "Off"},
]
for p in params:
    if p["key"] in {"rule_interval", "rule_seed", "rule_every", "rule_for", "rule_offset",
                    "rule_vary_every", "rule_low", "rule_high", "rule_groove_amount"}:
        p["nudge_pct"] = 3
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
        f'text cx=1029 cy=99 label="{"H Hardware   M Mute" if PUBLIC else "H Hardware   S Source   T Target   M Mute"}" size=1.1 color=a6abb8',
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
        layout.append(f'readout cx={x} cy=587 w=104 h=26 label="" key={key} box=0 tsize=19 tcolor=f1f3f8')
    for x, width, label, key in ((52, 72, "COPY", "copy_step"), (133, 78, "PASTE", "paste_step"),
                                  (214, 72, "UNDO", "undo"), (292, 72, "REDO", "redo"),
                                  (387, 106, "CLR STEP", "clear"),
                                  (524, 155, "CLEAR TRACK", "clear_track")):
        layout.append(f'button cx={x} cy=652 w={width} h=42 label="{label}" key={key} when=screen_mode:Grid')
    layout.extend([
        'text cx=678 cy=620 label="ENTRY" size=1.1 color=a6abb8',
        'enum_h cx=678 cy=652 sw=66 sh=42 key=advance_mode label="" when=screen_mode:Grid',
        'text cx=817 cy=620 label="BY" size=1.1 color=a6abb8',
        'stepper cx=817 cy=652 w=115 h=36 label="" key=advance_by tsize=19 tcolor=edf0f7 when=screen_mode:Grid',
        'text cx=971 cy=620 label="ROWS" size=1.1 color=a6abb8',
        'stepper cx=971 cy=652 w=170 h=36 label="" key=page tsize=17 tcolor=edf0f7 when=screen_mode:Grid',
        'text cx=1170 cy=620 label="PATTERN" size=1.1 color=a6abb8',
        'stepper cx=1170 cy=652 w=180 h=36 label="" key=pattern tsize=17 tcolor=edf0f7 when=screen_mode:Grid',
    ])
    grid_popups()
    keys = ["pitch", "velocity", "gate", "timing", "length", "division", "channel", "destination",
            "eu_pulses", "eu_rotate", "eu_note", "eu_velocity", "scale", "root", "swing", "advance_by"]
    layout.append('qlinks "GRID" = ' + ",".join(keys))


grid_tab()
if not PUBLIC:
    layout.extend([
        '[tab PATTERN]',
        'text cx=640 cy=130 label="PATTERN TRANSITIONS" size=2.0 color=eef0f6',
        'text cx=250 cy=205 label="CURRENT PATTERN" size=1.2 color=a6abb8',
        'readout cx=250 cy=245 w=250 h=36 label="" key=pattern box=0 tsize=25 tcolor=edf0f7',
        'text cx=640 cy=205 label="TARGET PATTERN" size=1.2 color=a6abb8',
        'stepper cx=640 cy=245 w=260 h=40 label="" key=launch_target tsize=24 tcolor=edf0f7',
        'text cx=1040 cy=205 label="SEED" size=1.2 color=a6abb8',
        'stepper cx=1040 cy=245 w=230 h=40 label="" key=launch_seed tsize=24 tcolor=edf0f7',
        'text cx=410 cy=320 label="WHEN" size=1.2 color=a6abb8',
        'enum_h cx=410 cy=360 sw=155 sh=45 key=launch_mode label=""',
        'text cx=965 cy=320 label="MORPH LENGTH / BARS" size=1.2 color=a6abb8',
        'enum_h cx=965 cy=360 sw=70 sh=45 key=launch_bars label=""',
        'readout cx=640 cy=435 w=760 h=40 label="" key=launch_status box=0 tsize=23 tcolor=edf0f7',
        'button cx=330 cy=525 w=260 h=60 label="LAUNCH" key=launch_go',
        'button cx=640 cy=525 w=260 h=60 label="CANCEL" key=launch_cancel',
        'button cx=950 cy=525 w=260 h=60 label="NEW SEED" key=launch_shuffle',
        'text cx=640 cy=595 label="MORPH PLAYS A SEEDED MIX  /  BOTH PATTERNS STAY INTACT" size=1.1 color=a6abb8',
        'text cx=640 cy=630 label="USE LAUNCH FOR THE SELECTED MODE  /  GRID ARROWS SWITCH IMMEDIATELY" size=1.0 color=9298a6',
        'text cx=640 cy=660 label="4/4* = HOST DID NOT REPORT A TIME SIGNATURE" size=1.0 color=7d8391',
        'qlinks "PATTERN" = launch_target,launch_mode,launch_bars,launch_seed',
    ])
    layout.extend([
        '[tab RULES]',
        'list x=34 y=154 w=1212 h=199 cols=5 rows=8 th=24 gap=1 key=ruleline tsize=17 tcolor=e5e8f0 tfont=Roboto tweight=regular talign=left tx=12 ttw=224',
        'readout cx=132 cy=418 w=80 h=34 label="" key=rule_source box=0 tsize=28 tcolor=7ce0c8',
        'readout cx=288 cy=418 w=80 h=34 label="" key=rule_target box=0 tsize=28 tcolor=f5c26b',
        'readout cx=690 cy=410 w=574 h=38 label="" key=rule_summary box=0 tsize=25 tcolor=f2f4f8 talign=left',
        'readout cx=690 cy=445 w=574 h=27 label="" key=rule_schedule box=0 tsize=17 tcolor=a6abb8 talign=left',
        'readout cx=1116 cy=444 w=212 h=28 label="" key=rule_panel_status box=0 tsize=15 tcolor=e8ebf2',
        'text cx=125 cy=492 label="Bank" size=1.3 color=a6abb8',
        'stepper cx=125 cy=518 w=168 h=34 label="" key=rule_page tsize=18 tcolor=edf0f7',
        'text cx=331 cy=492 label="Rule slot" size=1.3 color=a6abb8',
        'stepper cx=331 cy=518 w=190 h=34 label="" key=rule_slot tsize=18 tcolor=edf0f7',
        'enum_h cx=733 cy=518 sw=148 sh=38 key=rule_view label=""',
        'enum_h cx=1121 cy=518 sw=106 sh=38 key=rule_enabled label=""',
    ])


    def rule_controls(view, fields, start=0, gate=None):
        condition = f' gate={gate}' if gate else ''
        for index, (label, key) in enumerate(fields, start):
            x = 151 + (index % 5) * 244
            y = 561 + (index // 5) * 64
            layout.append(f'text cx={x} cy={y} label="{label}" size=1.32 color=a6abb8 when=rule_view:{view}{condition}')
            layout.append(f'stepper cx={x} cy={y+31} w=210 h=34 label="" key={key} tsize=17 tcolor=edf0f7 when=rule_view:{view}{condition}')


    rule_controls("Rule", [("Source track", "rule_source"), ("Target track", "rule_target"), ("Action", "rule_action")])
    layout.append('text cx=883 cy=561 label="Intensity" size=1.32 color=a6abb8 when=rule_view:Rule')
    layout.append('stepper cx=883 cy=592 w=210 h=34 label="" key=rule_amount tsize=17 tcolor=edf0f7 when=rule_view:Rule gate=rule_groove_view:0')
    layout.append('stepper cx=883 cy=592 w=210 h=34 label="" key=rule_groove_amount tsize=17 tcolor=edf0f7 when=rule_view:Rule gate=rule_groove_view:1')
    rule_controls("Rule", [("Chance %", "rule_chance")], start=4)
    rule_controls("Rule", [("Interval", "rule_interval"), ("Interval unit", "rule_int_unit"),
                           ("Pitch mode", "rule_pitch"), ("Contour", "rule_contour")], start=5, gate="rule_groove_view:0")
    rule_controls("Rule", [("Direction", "rule_direction"), ("Reach", "rule_reach"),
                           ("Reach unit", "rule_reach_unit"), ("Apply edit", "rule_apply")], start=5, gate="rule_groove_view:1")
    rule_controls("Rule", [("Seed", "rule_seed")], start=9)
    rule_controls("When", [("Every", "rule_every"), ("Every unit", "rule_every_unit"), ("Duration", "rule_for"),
                           ("Duration unit", "rule_for_unit"), ("Offset", "rule_offset"), ("Offset unit", "rule_offset_unit"),
                           ("Step clock", "rule_clock"), ("Apply edit", "rule_apply"), ("Source notes", "rule_source_mode"), ("Variation", "rule_vary")])
    rule_controls("Range", [("Seed", "rule_seed"), ("Variation", "rule_vary"), ("Vary every", "rule_vary_every"),
                            ("Variation unit", "rule_vary_unit"), ("Low note", "rule_low"), ("High note", "rule_high"),
                            ("Avoid / Lock", "rule_groove_amount"), ("Reach", "rule_reach"),
                            ("Reach unit", "rule_reach_unit"), ("Direction", "rule_direction")])
    layout.extend([
        'qlinks "RULES" = rule_source,rule_target,rule_action,rule_amount,rule_every,rule_every_unit,rule_for,rule_for_unit,rule_interval,rule_int_unit,rule_pitch,rule_chance,rule_groove_amount,rule_reach,rule_reach_unit,rule_direction',
    ])
(HERE / "layout.conf").write_text("\n".join(layout) + "\n")

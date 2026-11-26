#!/usr/bin/env python3
"""Create stable parameters for a disposable, non-musical input probe."""
import json
from pathlib import Path

here = Path(__file__).resolve().parent
params = [
    {'key': 'reserved', 'name': 'Reserved', 'min': 0, 'max': 1, 'default': 0},
    {'key': 'row_cursor', 'name': 'Cursor Row', 'min': 0, 'max': 7, 'default': 0,
     'display': 'int', 'dynamic_display': True},
    {'key': 'note', 'name': 'Test Q-Link', 'min': 0, 'max': 127, 'default': 60, 'display': 'int'},
    {'key': 'position', 'name': 'Selection', 'display': 'string'},
    {'key': 'hold_a', 'name': 'Touch A', 'min': 0, 'max': 1, 'default': 0, 'display': 'int'},
    {'key': 'hold_b', 'name': 'Touch B', 'min': 0, 'max': 1, 'default': 0, 'display': 'int'},
    {'key': 'status_a', 'name': 'Touch A Status', 'display': 'string'},
    {'key': 'status_b', 'name': 'Touch B Status', 'display': 'string'},
    {'key': 'popup', 'name': 'Popup', 'options': ['Off', 'On'], 'default': 'Off'},
    {'key': 'dismiss', 'name': 'Close', 'momentary': True},
    {'key': 'reset', 'name': 'Reset', 'momentary': True},
]
for i in range(1, 17):
    params.append({'key': f'cell_{i}', 'name': f'Cell {i}', 'display': 'string'})
params += [
    {'key': 'hold_c', 'name': 'Touch C', 'min': 0, 'max': 1, 'default': 0, 'display': 'int'},
    {'key': 'status_c', 'name': 'Touch C Status', 'display': 'string'},
]
(here / 'params.json').write_text(json.dumps(params, indent=2) + '\n')

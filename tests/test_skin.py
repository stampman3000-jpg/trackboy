#!/usr/bin/env python3
"""Check modal touch routing, tested wheel focus and persistent cycle switches."""
import json
from itertools import combinations
from pathlib import Path
from PIL import Image

root = Path(__file__).resolve().parents[1] / 'mpc'
skin = root / 'build' / 'skin' / 'Stampman3000 - VST - TrackBoy' / 'Plugin Skins'
params = {p['key']: i for i, p in enumerate(json.loads((root / 'params.json').read_text()))}
tui = json.loads((skin / 'TUI.json').read_text())
defs = {x['key']: x['value'] for x in tui['pageData']['componentDefinitions']['localComponentDefinitions']}
grid_mode = f'IndexedEnabling/0/4/Parameter {params["screen_mode"]}'
step_mode = f'IndexedEnabling/1/4/Parameter {params["screen_mode"]}'
track_mode = f'IndexedEnabling/2/4/Parameter {params["screen_mode"]}'
tools_mode = f'IndexedEnabling/3/4/Parameter {params["screen_mode"]}'
with Image.open(skin / 'sh_cycle_touch.png') as touch:
    assert touch.mode == 'RGBA' and touch.getpixel((0, 0))[3] == 1
    cycle_touch_size = touch.size
page = defs['GRID|GRID']['componentsData']
for name in ('COPY', 'PASTE', 'UNDO', 'REDO', 'CLR STEP', 'CLR TRK', 'SELECT'):
    buttons = [c for c in page if c['componentData'].get('name') == name and
               grid_mode in c['bounds']['additionalInvalidatingHandles']]
    assert len(buttons) == 1 and buttons[0]['bounds']['acceptsHWFocus'] == 'No'
select = next(c for c in page if c['componentData'].get('name') == 'SELECT')
select_def = defs[select['componentData']['type']]
assert select['handle remapping']['map'] == [{'key': 'Data', 'value': f'Parameter {params["select_mode"]}'}]
assert any(a['onAction'] == 'Mouse Down' and a['handler'] == 'Toggle Switch' for a in select_def['actions'])
select_button = next(c['componentData']['data'] for c in select_def['componentsData']
                     if c['componentData']['type'] == 'Button')
assert select_button['onImage'] == select_button['offImage'] == 'sh_select_touch.png'
with Image.open(skin / 'sh_select_touch.png') as stouch:
    assert stouch.mode == 'RGBA' and stouch.getpixel((0, 0))[3] == 1 and stouch.size == (88, 48)
select_images = [c for c in page if c['componentData'].get('name') in ('SELECT off', 'SELECT on')]
assert len(select_images) == 2
for image in select_images:
    state = image['componentData']['name'].endswith(' on')
    assert image['bounds']['additionalInvalidatingHandles'] == [
        grid_mode, f'IndexedEnabling/{int(state)}/2/Parameter {params["select_mode"]}'
    ]
    assert image['bounds']['acceptsHWFocus'] == 'No'
    assert page.index(image) < page.index(select)
clear_step = next(c for c in page if c['componentData'].get('name') == 'CLR STEP')
clear_track = next(c for c in page if c['componentData'].get('name') == 'CLR TRK')
assert select['bounds']['bounds'].split()[2:] == clear_step['bounds']['bounds'].split()[2:]
assert select['bounds']['bounds'].split()[2:] == clear_track['bounds']['bounds'].split()[2:]
assert any(c['componentData'].get('name') == 'CLEAR TRACK' and
           track_mode in c['bounds']['additionalInvalidatingHandles'] for c in page)
with Image.open(skin / 'sh_btn_select_mode_SELECT_off.png') as select_off, \
     Image.open(skin / 'sh_btn_select_mode_SELECT_on.png') as select_on, \
     Image.open(skin / 'sh_btn_clear_CLR_STEP_off.png') as clear_off, \
     Image.open(skin / 'sh_seg_advance_mode_0_on.png') as hold_on:
    assert select_off.size == select_on.size == clear_off.size == (88, 48)
    assert select_off.getpixel((5, 10)) == clear_off.getpixel((5, 10))
    assert select_on.getpixel((5, 10)) == hold_on.getpixel((5, 10))
for key in ('destination', 'channel', 'advance_by', 'page', 'group', 'pattern'):
    for control in (key, f'{key}_prev', f'{key}_next'):
        hits = [c for c in page if grid_mode in c['bounds']['additionalInvalidatingHandles'] and
                any(m['key'] == 'Data' and m['value'] == f'Parameter {params[control]}'
                    for m in c['handle remapping']['map'])]
        assert len(hits) == 1 and min(map(float, hits[0]['bounds']['bounds'].split()[2:])) >= 48, ('GRID', control)
for key in ('pitch', 'velocity', 'gate', 'timing', 'roll_length', 'period'):
    hits = [c for c in page if c['componentData']['type'].startswith('shReadout') and
            c['handle remapping']['map'] == [{'key': 'Data', 'value': f'Parameter {params[key]}'}]]
    assert len(hits) == 1, ('GRID', key)
    x, y, w, h = map(float, hits[0]['bounds']['bounds'].split())
    assert 0 <= x and x + w <= 1280 and 0 <= y and y + h <= 628, ('GRID', key)
    # Tap-to-edit: tapping the readout takes touch + data-wheel focus and edits the same
    # parameter the Step popup stepper edits (Mouse Down drives the Q-Link handler: tap then drag).
    edit = hits[0]
    definition = defs[edit['componentData']['type']]
    assert any(a['onAction'] == 'Mouse Down' and a['handler'] == 'Q-Link' and a['handleName'] == 'Data'
               for a in definition['actions']), ('GRID', key)
    assert any(p['componentData']['type'] == 'Focus' for p in definition['componentsData']), ('GRID', key)
    assert edit['bounds']['acceptsHWFocus'] == 'Yes', ('GRID', key)
    assert edit['bounds']['additionalInvalidatingHandles'] == [grid_mode], ('GRID', key)
    assert not definition.get('ignoreMousePresses'), ('GRID', key)
for key, mode in (('copy_pattern', tools_mode), ('paste_pattern', tools_mode),
                  ('eu_generate', tools_mode), ('velocity_scale', track_mode), ('velocity_fixed', track_mode)):
    hits = [c for c in page if mode in c['bounds']['additionalInvalidatingHandles'] and
            any(m['value'] == f'Parameter {params[key]}' for m in c['handle remapping']['map'])]
    assert len(hits) == 1, ('GRID', key, len(hits))
    _, y, _, h = map(float, hits[0]['bounds']['bounds'].split())
    assert y >= 0 and y + h <= 628
eu_layer_hits = [c for c in page if tools_mode in c['bounds']['additionalInvalidatingHandles'] and
                 any(m['value'] == f'Parameter {params["eu_layer"]}' for m in c['handle remapping']['map'])]
assert len(eu_layer_hits) == 2
for h in eu_layer_hits:
    _, y, _, bh = map(float, h['bounds']['bounds'].split())
    assert y >= 0 and y + bh <= 628
scope_hits = [c for c in page if tools_mode in c['bounds']['additionalInvalidatingHandles'] and
              any(m['value'] == f'Parameter {params["key_scope"]}' for m in c['handle remapping']['map'])]
assert [h['bounds']['bounds'].split()[2:] for h in eu_layer_hits] == [
    h['bounds']['bounds'].split()[2:] for h in scope_hits]
with Image.open(skin / 'sh_seg_key_scope_0_on.png') as scope_on:
    for option in range(2):
        with Image.open(skin / f'sh_seg_eu_layer_{option}_on.png') as on, \
             Image.open(skin / f'sh_seg_eu_layer_{option}_off.png') as off:
            assert on.size == off.size == scope_on.size
            assert on.getpixel((10, 2)) == scope_on.getpixel((10, 2))
            assert on.getpixel((10, 2)) != off.getpixel((10, 2))
for prefix, count, popup in [('cell', 128, 'popup_step'), ('head', 8, 'popup_track')]:
    for i in range(1, count + 1):
        cell = next(x for x in page if x['componentData']['name'] == f'{prefix} {i}')
        assert cell['bounds']['additionalInvalidatingHandles'] == [grid_mode]
        mapping = {m['key']: m['value'] for m in cell['handle remapping']['map']}
        assert mapping['Tap'] == f'Parameter {params[f"{prefix}_{i}"]}'
        assert mapping['Popup'] == f'Parameter {params[popup]}'
        if prefix == 'cell':
            assert mapping['Data'] == f'Parameter {params["row_cursor"]}'
            assert cell['bounds']['acceptsHWFocus'] == 'Yes'
        definition = defs[cell['componentData']['type']]
        assert any(a['onAction'] == 'Double Click' and a['handleName'] == 'Popup' for a in definition['actions'])
        button = next(p['componentData']['data'] for p in definition['componentsData'] if p['componentData']['type'] == 'Button')
        assert button['onImage'] == button['offImage']
        if prefix == 'cell': assert button['handleName'] == 'Data'
        images = [x for x in page if x['componentData']['name'] in (f'{prefix} {i} image 0', f'{prefix} {i} image 1')]
        assert len(images) == 2 and all(page.index(x) < page.index(cell) for x in images)
        assert len([x for x in page if x['componentData']['name'] == f'{prefix} {i} passive label']) == 1
for label, mode in (('Step', step_mode), ('Track', track_mode), ('Tools', tools_mode)):
    modal = [x for x in page if x['componentData']['name'] == 'Mode' and mode in x['bounds']['additionalInvalidatingHandles']]
    assert len(modal) == 1
    matte = next(x for x in page if x['componentData']['name'] == 'Popup matte' and
                 x['bounds']['additionalInvalidatingHandles'] == [mode])
    last_cell = next(x for x in page if x['componentData']['name'] == 'cell 128')
    assert page.index(last_cell) < page.index(matte) < page.index(modal[0])
    assert matte['bounds']['acceptsHWFocus'] == 'No' and matte['handle remapping']['map'] == []
    panel_x, panel_y, panel_w, panel_h = map(float, modal[0]['bounds']['bounds'].split())
    assert panel_x >= 0 and panel_y >= 0 and panel_x + panel_w <= 1280 and panel_y + panel_h <= 628
    if mode == step_mode:
        assert panel_y >= 60 + 9*25 + 24  # Ten visible rows.
    else:
        head = next(x for x in page if x['componentData']['name'] == 'head 3')
        head_x, _, head_w, _ = map(float, head['bounds']['bounds'].split())
        assert panel_x >= head_x + head_w  # Three fully visible tracks.
    with Image.open(skin / modal[0]['componentData']['data']['image']) as image:
        assert image.size == (panel_w, panel_h)
    dock_taps = set()
    for control in page:
        if mode not in control['bounds']['additionalInvalidatingHandles'] or not control['handle remapping']['map']:
            continue
        x, y, w, h = map(float, control['bounds']['bounds'].split())
        name = control['componentData']['name']
        if name.endswith(f' tap in {label}'):
            kind, index, *_ = name.split()
            dock_taps.add((kind, int(index)))
            tap = {m['key']: m['value'] for m in control['handle remapping']['map']}
            assert tap['Tap'] == f'Parameter {params[f"{kind}_{index}"]}' and 'Popup' not in tap
            assert [mode] == control['bounds']['additionalInvalidatingHandles']
            assert all(a['onAction'] != 'Double Click' for a in defs[control['componentData']['type']]['actions'])
            assert (y+h <= panel_y if mode == step_mode else x+w <= panel_x), name
            continue
        assert panel_x <= x and x + w <= panel_x + panel_w, control['componentData']['name']
        assert panel_y <= y and y + h <= panel_y + panel_h, control['componentData']['name']
    expected_taps = ({('cell', i) for i in range(1,81)} | {('head', i) for i in range(1,9)}
                     if mode == step_mode else {('head', i) for i in range(1,4)})
    assert dock_taps == expected_taps, ('GRID', label)
    close = next(x for x in page if x['componentData']['name'] == 'CLOSE' and mode in x['bounds']['additionalInvalidatingHandles'])
    _, close_y, _, close_h = map(float, close['bounds']['bounds'].split())
    assert 0 <= close_y - panel_y and close_y + close_h - panel_y <= 52
for mode in (track_mode, tools_mode):
    tabs = [c for c in page if mode in c['bounds']['additionalInvalidatingHandles'] and
            any(m['value'] == f'Parameter {params["track_page"]}' for m in c['handle remapping']['map'])]
    assert tabs, ('GRID', mode)
    for key in ('track_select','track_select_prev','track_select_next'):
        assert any(c['bounds']['additionalInvalidatingHandles'] == [mode] and
                   any(m['value'] == f'Parameter {params[key]}' for m in c['handle remapping']['map'])
                   for c in page), ('GRID', mode, key)
for key in ('velocity_scale', 'velocity_fixed'):
    for control in (key, f'{key}_prev', f'{key}_next'):
        assert any(c['bounds']['additionalInvalidatingHandles'] == [track_mode] and
                   any(m['value'] == f'Parameter {params[control]}' for m in c['handle remapping']['map'])
                   for c in page), ('GRID', control)
for mode, keys in ((track_mode, ('length', 'division', 'destination', 'channel', 'default_gate',
                                 'default_vel', 'velocity_mode', 'velocity_scale', 'velocity_fixed',
                                 'mute', 'audition', 'copy_track', 'paste_track', 'clear_track')),
                   (tools_mode, ('length', 'scale', 'root', 'swing', 'eu_pulses', 'eu_rotate', 'eu_note',
                                 'eu_velocity', 'key_scope', 'input_scale', 'follow', 'eu_generate',
                                 'copy_pattern', 'paste_pattern', 'bridge_mode'))):
    for key in keys:
        assert any(mode in c['bounds']['additionalInvalidatingHandles'] and
                   any(m['value'] == f'Parameter {params[key]}' for m in c['handle remapping']['map'])
                   for c in page), ('GRID', mode, key)
for i in range(1, 5):
    kind = f'shTrig_cycle_btn_{i}_{i}'
    target = next(x for x in page if x['componentData']['type'] == kind)
    _, _, w, h = map(float, target['bounds']['bounds'].split())
    assert cycle_touch_size == (w, h)
    assert target['bounds']['additionalInvalidatingHandles'] == [step_mode]
    assert target['handle remapping']['map'] == [{'key': 'Data', 'value': f'Parameter {params[f"cycle_btn_{i}"]}'}]
    button = next(x['componentData']['data'] for x in defs[kind]['componentsData'] if x['componentData']['type'] == 'Button')
    assert button['onImage'] == button['offImage'] == 'sh_cycle_touch.png'
    images = [x for x in page if x['componentData']['name'] in (f'Cycle {i} on', f'Cycle {i} off')]
    assert len(images) == 2
    for image in images:
        state = image['componentData']['name'].endswith(' on')
        assert image['bounds']['additionalInvalidatingHandles'] == [step_mode, f'IndexedEnabling/{int(state)}/2/Parameter {params[f"cycle_{i}"]}']
        assert page.index(image) < page.index(target)
qlinks = json.loads((skin / 'Q-Links.json').read_text())['Screen Mode Q-Links']['map']
grid_links = next(item['Q-Links'] for item in qlinks if item['Tab'] == 1)
# 4x4 Q-Link layout. Columns, left to right: step note values | step roll + cycle | track setup |
# Euclid generation. Each column is listed top to bottom; the skin numbers Q-Links with the top
# row as Q13-Q16 and the bottom row as Q1-Q4.
QLINK_COLUMNS = [
    ['pitch', 'velocity', 'gate', 'timing'],
    ['roll_length', 'rate', 'roll_end_velocity', 'period'],
    ['length', 'division', 'scale', 'root'],
    ['eu_pulses', 'eu_rotate', 'eu_note', 'eu_velocity'],
]
expected = {}
for col, keys in enumerate(QLINK_COLUMNS):
    for row, key in enumerate(keys):
        expected[f'Q-Link {13 + col - 4 * row}'] = params[key]
assert grid_links == expected, grid_links
assert [t['tabName'] for t in tui['pageData']['tabs']] == ['GRID', 'GUIDE']
guide = defs['GUIDE|GUIDE']['componentsData']
assert all(not c['handle remapping']['map'] for c in guide)
assert all(not defs.get(c['componentData']['type'], {}).get('actions') for c in guide)
guide_links = next(item['Q-Links'] for item in qlinks if item['Tab'] == 2)
assert all(value == -1 for value in guide_links.values())
with Image.open(skin / 'sh_bg_1.png') as guide_image:
    assert guide_image.size == (1280, 628)
guide_text = (root / 'layout.conf').read_text().split('[tab GUIDE]', 1)[1]
for item in ('Tap track header', 'Double-tap track header', 'Tap a step', 'Double-tap step', 'SELECT on + tap', 'Shift + jog',
             'CLR STEP', 'CLR TRK', 'HOLD / ADVANCE', 'GENERATE', 'Shift-click', 'Cmd-click',
             'Cmd-A', 'Shift-Up / Down', 'Option-Up / Down', 'Return / Escape', 'Delete / Backspace',
             'Cmd-C / X / V', 'Cmd-Z / Shift-Cmd-Z', 'AWSEDFTGYHUJKOL', 'Z / X',
             "Use the MPC's own Undo / Redo for native clip edits."):
    assert f'label="{item}"' in guide_text, item

# Two components can overlap only if their gates are mutually exclusive.
for tab in tui['pageData']['tabs']:
    controls = []
    for part in defs[tab['componentName']]['componentsData']:
        if part['bounds'].get('additionalInvalidatingHandles'):
            assert part['bounds'].get('version') == 2, (tab['tabName'], part['componentData'].get('name'))
        cd = part['componentData']
        if not defs.get(cd['type'], {}).get('actions'): continue
        gates = {}
        for handle in part['bounds']['additionalInvalidatingHandles']:
            if handle.startswith('IndexedEnabling/'):
                _, value, _, parameter = handle.split('/')
                gates[parameter] = value
        coords = tuple(map(float, part['bounds']['bounds'].split()))
        controls.append((cd['name'], coords, gates))
    for (name, (x,y,w,h), gates), (other, (u,v,a,b), other_gates) in combinations(controls, 2):
        if any(gates[p] != other_gates[p] for p in gates.keys() & other_gates.keys()): continue
        assert min(x+w,u+a) <= max(x,u) or min(y+h,v+b) <= max(y,v), (tab['tabName'], name, other)
print('Tracker core GRID skin, modal, and controls passed')

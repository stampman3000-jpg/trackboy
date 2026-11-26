#!/usr/bin/env python3
"""Check modal touch routing, tested wheel focus and persistent cycle switches."""
import json
import os
from itertools import combinations
from pathlib import Path
from PIL import Image

PUBLIC = os.environ.get('TRACKERBOY_PUBLIC', '0') in ('1', 'true', 'TRUE', 'yes')

root = Path(__file__).resolve().parents[1] / 'mpc'
skin = root / 'build' / 'skin' / 'johnny - VST - TrackBoy' / 'Plugin Skins'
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
for name in ('COPY', 'PASTE', 'UNDO', 'REDO', 'CLR STEP', 'CLEAR TRACK'):
    buttons = [c for c in page if c['componentData'].get('name') == name and
               grid_mode in c['bounds']['additionalInvalidatingHandles']]
    assert len(buttons) == 1 and buttons[0]['bounds']['acceptsHWFocus'] == 'No'
for key in ('destination', 'channel', 'advance_by', 'page', 'pattern'):
    for control in (key, f'{key}_prev', f'{key}_next'):
        hits = [c for c in page if grid_mode in c['bounds']['additionalInvalidatingHandles'] and
                any(m['value'] == f'Parameter {params[control]}' for m in c['handle remapping']['map'])]
        assert len(hits) == 1 and float(hits[0]['bounds']['bounds'].split()[-1]) == 36, ('GRID', control)
for key in ('pitch', 'velocity', 'gate', 'timing', 'roll_length', 'period'):
    hits = [c for c in page if c['componentData']['type'].startswith('shReadout') and
            c['handle remapping']['map'] == [{'key': 'Data', 'value': f'Parameter {params[key]}'}]]
    assert len(hits) == 1, ('GRID', key)
    x, y, w, h = map(float, hits[0]['bounds']['bounds'].split())
    assert 0 <= x and x + w <= 1280 and 0 <= y and y + h <= 628, ('GRID', key)
for key, mode in (('copy_pattern', tools_mode), ('paste_pattern', tools_mode),
                  ('eu_generate', tools_mode), ('velocity_scale', track_mode), ('velocity_fixed', track_mode)):
    hits = [c for c in page if mode in c['bounds']['additionalInvalidatingHandles'] and
            any(m['value'] == f'Parameter {params[key]}' for m in c['handle remapping']['map'])]
    assert len(hits) == 1, ('GRID', key, len(hits))
    _, y, _, h = map(float, hits[0]['bounds']['bounds'].split())
    assert y >= 0 and y + h <= 628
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
    assert 0 <= close_y - panel_y and close_y + close_h - panel_y <= 43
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
                                 'copy_pattern', 'paste_pattern'))):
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
assert {params[k] for k in ('pitch', 'velocity', 'gate', 'timing', 'advance_by')} <= set(grid_links.values())
if PUBLIC:
    assert [t['tabName'] for t in tui['pageData']['tabs']] == ['GRID']
else:
    assert [t['tabName'] for t in tui['pageData']['tabs']] == ['GRID', 'PATTERN', 'RULES']
    pattern_page = defs['PATTERN|PATTERN']['componentsData']
    for key in ('pattern', 'launch_target', 'launch_mode', 'launch_bars', 'launch_seed',
                'launch_go', 'launch_cancel', 'launch_shuffle', 'launch_status',
                'launch_target_prev', 'launch_target_next', 'launch_seed_prev', 'launch_seed_next'):
        hits = [c for c in pattern_page if any(m['value'] == f'Parameter {params[key]}'
                for m in c['handle remapping']['map'])]
        assert hits, key
        for c in hits:
            x,y,w,h = map(float, c['bounds']['bounds'].split())
            assert x >= 0 and y >= 0 and x+w <= 1280 and y+h <= 628, key
    pattern_links = next(item['Q-Links'] for item in qlinks if item['Tab'] == 2)
    assert {params[k] for k in ('launch_target', 'launch_mode', 'launch_bars', 'launch_seed')} <= set(pattern_links.values())
    groove_keys = ('rule_groove_amount', 'rule_reach', 'rule_reach_unit', 'rule_direction')
    rules_page = defs['RULES|RULES']['componentsData']
    for key in ('rule_summary', 'rule_schedule', 'rule_panel_status'):
        readout = next(c for c in rules_page if c['componentData']['type'].startswith('shReadout') and
                       c['handle remapping']['map'] == [{'key': 'Data', 'value': f'Parameter {params[key]}'}])
        x, y, w, h = map(float, readout['bounds']['bounds'].split())
        assert 33 <= x and x+w <= 1246 and 280 <= y and y+h <= 378
    lamp = next(c for c in rules_page if c['componentData']['name'] == 'Rule lamp')
    assert lamp['bounds']['acceptsHWFocus'] == 'No' and lamp['handle remapping']['map'] == []
    strip = lamp['componentData']['data']
    assert strip['imageType'] == 'FilmStrip' and strip['handleName'] == f'Parameter {params["rule_lamp"]}'
    with Image.open(skin / strip['image']) as image:
        assert image.size == (22, 22 * strip['numFrames']) and strip['numFrames'] == 5
    for state, keys in enumerate((('rule_amount', 'rule_interval', 'rule_int_unit', 'rule_pitch', 'rule_contour'),
                                  ('rule_groove_amount', 'rule_direction', 'rule_reach', 'rule_reach_unit', 'rule_apply'))):
        gate = f'IndexedEnabling/{state}/3/Parameter {params["rule_groove_view"]}'
        for key in keys:
            for control in (key, f'{key}_prev', f'{key}_next'):
                assert any(c['bounds']['additionalInvalidatingHandles'] == [gate] and
                           any(m['value'] == f'Parameter {params[control]}' for m in c['handle remapping']['map'])
                           for c in rules_page), control
    for state, labels in enumerate((('Interval', 'Interval unit', 'Pitch mode', 'Contour'),
                                    ('Direction', 'Reach', 'Reach unit', 'Apply edit'))):
        gate = f'IndexedEnabling/{state}/3/Parameter {params["rule_groove_view"]}'
        for label in labels:
            assert any(c['componentData']['name'] == label and
                       c['bounds']['additionalInvalidatingHandles'] == [gate]
                       for c in rules_page), label
    range_mode = f'IndexedEnabling/2/3/Parameter {params["rule_view"]}'
    for key in groove_keys:
        for control in (key, f'{key}_prev', f'{key}_next'):
            assert any(range_mode in c['bounds']['additionalInvalidatingHandles'] and
                       any(m['value'] == f'Parameter {params[control]}' for m in c['handle remapping']['map'])
                       for c in rules_page), control
    rules_links = next(item['Q-Links'] for item in qlinks if item['Tab'] == 3)
    assert {params[k] for k in groove_keys} <= set(rules_links.values())
    with Image.open(skin / 'sh_seg_rule_enabled_1_on.png') as switch:
        switch.verify()

# Two components can overlap only if their gates are mutually exclusive.
# Compare intersections using shared parameter values, including a component
# with only the base view gate and one with a second action or mode gate.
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
        if gates.get(f'Parameter {params["rule_groove_view"]}') in ('0', '1'):
            gates.setdefault(f'Parameter {params["rule_view"]}', '0')
        coords = tuple(map(float, part['bounds']['bounds'].split()))
        controls.append((cd['name'], coords, gates))
    for (name, (x,y,w,h), gates), (other, (u,v,a,b), other_gates) in combinations(controls, 2):
        if any(gates[p] != other_gates[p] for p in gates.keys() & other_gates.keys()): continue
        assert min(x+w,u+a) <= max(x,u) or min(y+h,v+b) <= max(y,v), (tab['tabName'], name, other)
print('Tracker skin, modal, grid, pattern and rule controls passed')

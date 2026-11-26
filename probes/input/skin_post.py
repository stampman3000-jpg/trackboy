#!/usr/bin/env python3
"""Try two release handles and give the grid a dedicated wheel-focus value."""
from copy import deepcopy
import json
from pathlib import Path
import re
import sys
from PIL import Image, ImageDraw, ImageFont

here = Path(__file__).resolve().parent
skin = Path(sys.argv[1]) / 'Plugin Skins'
path = skin / 'TUI.json'
tui = json.loads(path.read_text())
defs = {x['key']: x['value'] for x in tui['pageData']['componentDefinitions']['localComponentDefinitions']}
params = {p['key']: i for i, p in enumerate(json.loads((here / 'params.json').read_text()))}
page = defs['INPUT|INPUT']

for letter in 'abc':
    prefix = f'shTrig_hold_{letter}_'
    entries = [(name, obj) for name, obj in defs.items() if name.startswith(prefix)]
    if len(entries) != 1:
        raise SystemExit(f'Expected one touch {letter} definition: {entries!r}')
    name, definition = entries[0]
    parts = [part for part in definition['componentsData'] if part['componentData']['type'] == 'Button']
    if len(parts) != 1:
        raise SystemExit(f'Expected one touch {letter} button')
    button = parts[0]['componentData']['data']
    placements = [part for part in page['componentsData'] if part['componentData']['type'] == name]
    if len(placements) != 1:
        raise SystemExit(f'Expected one touch {letter} placement')
    placements[0]['handle remapping']['map'].append({
        'key': 'ResetOnGestureEnd/Data',
        'value': f'ResetOnGestureEnd/Parameter {params[f"hold_{letter}"]}',
    })
    if letter in 'ac':
        # The native button receives touch; no extra parent Mouse Down toggle.
        definition['actions'] = [a for a in definition['actions'] if a['onAction'] != 'Mouse Down']
        for action in definition['actions']:
            action['handleName'] = 'ResetOnGestureEnd/Data'
        button['handleName'] = 'ResetOnGestureEnd/Data'
        button['gestureBehaviour'] = 'Hold' if letter == 'a' else 'Instant'
    else:
        # The parent receives Mouse Down; the child only paints an image.
        for action in definition['actions']:
            action['handleName'] = 'ResetOnGestureEnd/Data'
        parts[0]['componentData']['type'] = 'Image'
        parts[0]['componentData']['data'] = {
            'version': 2, 'imageType': 'Regular', 'colour': '0', 'image': button['offImage'],
        }

# A distinct double-tap control: the passive artwork cannot toggle the
# parameter on an ordinary touch; the parent handles Double Click only.
double_defs = [(name, obj) for name, obj in defs.items() if name.startswith('shTrig_popup_')]
if len(double_defs) != 1:
    raise SystemExit('Expected one double-tap definition')
double_def = double_defs[0][1]
action = deepcopy(double_def['actions'][0])
action['onAction'] = 'Double Click'
action['handler'] = 'Toggle Switch'
action['handleName'] = 'Data'
double_def['actions'] = [action]
part = next(x['componentData'] for x in double_def['componentsData'] if x['componentData']['type'] == 'Button')
img = part['data']['offImage']
part['type'] = 'Image'
part['data'] = {'version': 2, 'imageType': 'Regular', 'colour': '0', 'image': img}

cells = [x for x in page['componentsData'] if re.fullmatch(r'cell \d+', x['componentData']['name'])]
if len(cells) != 16:
    raise SystemExit(f'Expected 16 grid cells, found {len(cells)}')
for kind in {x['componentData']['type'] for x in cells}:
    definition = defs[kind]
    for action in definition['actions']:
        if action.get('handleName') == 'Data': action['handleName'] = 'Tap'
    for part in definition['componentsData']:
        data = part['componentData']['data']
        if data.get('handleName') == 'Data': data['handleName'] = 'Tap'
for cell in cells:
    mapping = cell['handle remapping']['map']
    old = next(x for x in mapping if x['key'] == 'Data')
    mapping.append({'key': 'Tap', 'value': old['value']})
    old['value'] = f'Parameter {params["row_cursor"]}'

# Right-hand cells try a genuine data-bound native Button as the wheel target.
# Its own picture is a one-alpha hit plate; separate passive images follow the
# cell selection, so touching the wheel target cannot flip the highlight.
variants = {}
for cell in list(cells):
    index = int(cell['componentData']['name'].split()[-1])
    if index % 2: continue
    original = cell['componentData']['type']
    if original not in variants:
        clone = deepcopy(defs[original])
        button = next(x['componentData']['data'] for x in clone['componentsData'] if x['componentData']['type'] == 'Button')
        on_image, off_image = button['onImage'], button['offImage']
        with Image.open(skin / off_image) as old:
            size = old.size
        hit = 'sh_wheel_cell_hit.png'
        Image.new('RGBA', size, (0, 0, 0, 1)).save(skin / hit)
        button['onImage'] = button['offImage'] = hit
        button['handleName'] = 'Data'
        # Test whether the same cell can retain its single-tap selection and
        # wheel focus while the parent receives a double-tap for a popup.
        double = deepcopy(clone['actions'][0])
        double['onAction'] = 'Double Click'
        double['handler'] = 'Toggle Switch'
        double['handleName'] = 'Popup'
        clone['actions'].append(double)
        new = original + '_wheel'
        tui['pageData']['componentDefinitions']['localComponentDefinitions'].append({'key': new, 'value': clone})
        variants[original] = (new, off_image, on_image)
    new, off_image, on_image = variants[original]
    cell['componentData']['type'] = new
    cell['handle remapping']['map'].append({'key': 'Popup', 'value': f'Parameter {params["popup"]}'})
    for state, img in enumerate((off_image, on_image)):
        indicator = deepcopy(cell)
        indicator['componentData'] = {'version': 1, 'name': f'cell {index} indicator {state}', 'type': 'Image',
                                      'data': {'version': 2, 'imageType': 'Regular', 'colour': '0', 'image': img}}
        indicator['handle remapping']['map'] = []
        indicator['bounds']['acceptsHWFocus'] = 'No'
        indicator['bounds']['additionalInvalidatingHandles'] = [f'IndexedEnabling/{state}/2/Parameter {params[f"cell_{index}"]}']
        page['componentsData'].insert(page['componentsData'].index(cell), indicator)

path.write_text(json.dumps(tui, indent=2) + '\n')

# The stock bitmap caption is dark against this probe's dark button colour.
for label, prefix in [('HOLD A', 'hold_a'), ('HOLD B', 'hold_b'), ('HOLD C', 'hold_c'),
                      ('DOUBLE TAP', 'popup'), ('CLOSE', 'dismiss'), ('RESET', 'reset')]:
    for image in skin.glob(f'sh_btn_{prefix}_*.png'):
        with Image.open(image) as old:
            w, h = old.size
        active = image.stem.endswith('_on')
        pic = Image.new('RGB', (w, h), '#604674' if active else '#20172a')
        draw = ImageDraw.Draw(pic)
        draw.line((0, h-1, w-1, h-1), fill='#c6a1df' if active else '#493956')
        font = ImageFont.load_default(size=24)
        draw.text((w/2, h/2), label, font=font, fill='#e9dfec', anchor='mm')
        pic.save(image)

#!/usr/bin/env python3
"""Finish the TrackerBoy MPC skin with 2x-supersampled hardware craft."""
from copy import deepcopy
from functools import lru_cache
import json
import os
from pathlib import Path
from random import Random
import re
import shlex
import sys
from PIL import Image, ImageChops, ImageDraw, ImageFont

SS = 2

here = Path(__file__).resolve().parent
skin = Path(sys.argv[1]) / 'Plugin Skins'
parameters = json.loads((here / 'params.json').read_text())
params = {x['key']: i for i, x in enumerate(parameters)}

ACCENTS = {
    'orchid': ('#b78ce6', '#cda9f4', '#312342'),
    'teal': ('#5bc8af', '#85e8d0', '#162d28'),
    'amber': ('#e9a94f', '#f7ca7c', '#332414'),
    'rose': ('#d86c7c', '#f094a2', '#351b21'),
    'slate': ('#8a7d99', '#b8acc4', '#241e2c'),
}


@lru_cache(maxsize=None)
def font(size, bold=False):
    """Load Titillium Web / Helvetica Neue / fallback sans font at integer px size."""
    px = max(1, int(round(size)))
    family = 'TitilliumWeb-SemiBold.ttf' if bold else 'TitilliumWeb-Regular.ttf'
    directory = os.environ.get('TRACKERBOY_SKIN_FONT_DIR')
    candidates = [str(Path(directory) / family)] if directory else []
    candidates.extend((
        '/System/Library/Fonts/HelveticaNeue.ttc',
        '/System/Library/Fonts/Supplemental/Arial Bold.ttf' if bold else '/System/Library/Fonts/Supplemental/Arial.ttf',
        'LiberationSans-Bold.ttf' if bold else 'LiberationSans-Regular.ttf',
        '/System/Library/Fonts/Helvetica.ttc',
    ))
    for candidate in candidates:
        try:
            index = 1 if candidate.endswith('HelveticaNeue.ttc') and bold else 0
            return ImageFont.truetype(candidate, px, index=index)
        except OSError:
            continue
    return ImageFont.load_default(size=px)


@lru_cache(maxsize=None)
def _grain_mask(seed, tile=128):
    """Create a repeatable powder-coat micro-grain alpha mask."""
    rng = Random(seed)
    vals = bytearray(tile * tile)
    for idx in range(tile * tile):
        v = rng.randint(0, 255)
        vals[idx] = 24 if v < 40 else 0
    return Image.frombytes('L', (tile, tile), bytes(vals))


def _make_chassis(w, h, seed=108, top_col=(23, 24, 28), bot_col=(11, 12, 15), rail_top=True, rail_bot=True, bolts=True):
    """Render a 2x-supersampled anodized carbon-black chassis canvas with gradient and grain."""
    W, H = w * SS, h * SS
    grad = Image.linear_gradient('L').resize((W, H), Image.Resampling.BILINEAR)
    top_im = Image.new('RGB', (W, H), top_col)
    bot_im = Image.new('RGB', (W, H), bot_col)
    base = Image.composite(bot_im, top_im, grad).convert('RGBA')

    # Subtle powder-coat speckle overlay
    tile = _grain_mask(seed)
    speck = Image.new('RGBA', (W, H), (242, 245, 255, 8))
    mask = Image.new('L', (W, H), 0)
    for yy in range(0, H, tile.height):
        for xx in range(0, W, tile.width):
            mask.paste(tile, (xx, yy))
    speck_layer = Image.new('RGBA', (W, H), (0, 0, 0, 0))
    speck_layer.paste(speck, (0, 0), mask)
    base = Image.alpha_composite(base, speck_layer)

    draw = ImageDraw.Draw(base)
    # Outer anodized frame bevel
    draw.rectangle((0, 0, W - 1, H - 1), outline='#07080a', width=2)
    draw.rectangle((2, 2, W - 3, H - 3), outline='#2c2f38', width=2)

    if rail_top:
        draw.rectangle((4, 4, W - 5, 56), fill=(20, 21, 25, 255))
        draw.line((4, 4, W - 5, 4), fill='#363a45', width=2)
        draw.line((4, 56, W - 5, 56), fill='#07080a', width=2)
    if rail_bot:
        draw.rectangle((4, H - 56, W - 5, H - 5), fill=(15, 16, 19, 255))
        draw.line((4, H - 57, W - 5, H - 57), fill='#2c303a', width=2)
        draw.line((4, H - 5, W - 5, H - 5), fill='#07080a', width=2)

    if bolts:
        bx, by = 18 * SS, 15 * SS
        for x, y in ((bx, by), (W - bx, by), (bx, H - by), (W - bx, H - by)):
            _draw_bolt(draw, x, y, r=7 * SS)
    return base, draw


def _draw_bolt(draw, cx, cy, r=12):
    """Draw a countersunk hex machine bolt at 2x scale."""
    draw.ellipse((cx - r - 2, cy - r - 2, cx + r + 2, cy + r + 2), fill='#090a0d')
    draw.ellipse((cx - r, cy - r, cx + r, cy + r), fill='#202229', outline='#393d4a', width=2)
    draw.arc((cx - r + 1, cy - r + 1, cx + r - 1, cy + r - 1), start=200, end=340, fill='#596073', width=2)
    sr = max(4, r // 2)
    hex_pts = [(cx - sr // 2, cy - sr), (cx + sr // 2, cy - sr), (cx + sr, cy),
               (cx + sr // 2, cy + sr), (cx - sr // 2, cy + sr), (cx - sr, cy)]
    draw.polygon(hex_pts, fill='#0b0c10', outline='#14161b')


def _draw_stripes(draw, x, y, height=18, colors=('#5bc8af', '#b78ce6', '#e9a94f')):
    """Draw crisp 45-degree diagonal hardware brand/section stripes at 2x scale."""
    w = 6
    gap = 5
    slant = int(height * 0.52)
    for i, col in enumerate(colors):
        ox = x + i * (w + gap)
        pts = [(ox + slant, y), (ox + slant + w, y), (ox + w, y + height), (ox, y + height)]
        draw.polygon(pts, fill=col)


def _draw_card(draw, x, y, x2, y2, title=None, accent='orchid', header_h=24, fill='#121317', compact=False,
               title_size=22):
    """Draw a beveled module card with optional header band or compact corner-stripe badge (1x coords)."""
    X, Y, X2, Y2 = x * SS, y * SS, x2 * SS, y2 * SS
    rad = 6 * SS
    draw.rounded_rectangle((X, Y + 2, X2, Y2 + 2), radius=rad, fill='#060709')
    draw.rounded_rectangle((X, Y, X2, Y2), radius=rad, fill=fill, outline='#2a2d36', width=2)
    draw.line((X + rad, Y + 2, X2 - rad, Y + 2), fill='#383c48', width=2)

    if title is not None:
        col, hi, _ = ACCENTS[accent]
        if compact:
            _draw_stripes(draw, X + 9 * SS, Y + 5 * SS, height=9 * SS, colors=(col, hi, col))
            draw.text((X + 35 * SS, Y + 12 * SS), title.upper(), fill='#d6dae4',
                      font=font(22 * SS, bold=True), anchor='lm')
        else:
            hh = header_h * SS
            draw.rounded_rectangle((X + 2, Y + 2, X2 - 2, Y + hh), radius=max(4, rad - 2), fill='#191b22')
            draw.rectangle((X + 2, Y + hh - 6, X2 - 2, Y + hh), fill='#191b22')
            draw.line((X + 2, Y + hh, X2 - 2, Y + hh), fill='#090a0d', width=2)
            draw.line((X + 2, Y + hh + 2, X2 - 2, Y + hh + 2), fill='#262933', width=1)
            _draw_stripes(draw, X + 10 * SS, Y + (header_h - 11) * SS // 2, height=11 * SS, colors=(col, hi, col))
            draw.text((X + 42 * SS, Y + hh // 2), title.upper(), fill='#dfe3ed', font=font(title_size * SS, bold=True), anchor='lm')


def _draw_vfd_glass(draw, x, y, x2, y2, accent='#5bc8af', scanlines=True):
    """Draw a deep smoked-glass VFD/OLED readout bezel (1x input coords)."""
    X, Y, X2, Y2 = x * SS, y * SS, x2 * SS, y2 * SS
    rad = 5 * SS
    draw.rounded_rectangle((X, Y, X2, Y2), radius=rad, fill='#060709', outline='#2e323c', width=2)
    draw.rounded_rectangle((X + 2, Y + 2, X2 - 2, Y2 - 2), radius=max(2, rad - 2), outline='#030405', width=2)
    draw.line((X + rad, Y + 2, X2 - rad, Y + 2), fill=accent, width=2)
    draw.line((X + rad, Y2 - 1, X2 - rad, Y2 - 1), fill='#1f222a', width=2)
    if scanlines:
        for sy in range(Y + 6, Y2 - 4, 4):
            draw.line((X + 5, sy, X2 - 5, sy), fill='#0b0c10', width=1)


def _well(draw, x, y, w, h, scanlines=True, stepper_cap=True):
    """Draw a 2x-supersampled recessed VFD cavity for stepper or readout controls (1x coords)."""
    X, Y, W, H = x * SS, y * SS, w * SS, h * SS
    rad = 4 * SS
    draw.rounded_rectangle((X, Y, X + W - 1, Y + H - 1), radius=rad, fill='#08090c', outline='#313540', width=2)
    draw.line((X + rad, Y + 2, X + W - rad, Y + 2), fill='#040507', width=2)
    draw.line((X + rad, Y + H - 1, X + W - rad, Y + H - 1), fill='#20232c', width=2)
    if scanlines:
        for sy in range(Y + 6, Y + H - 4, 4):
            draw.line((X + 4, sy, X + W - 5, sy), fill='#0c0e12', width=1)
    if stepper_cap and W >= H * 3:
        cap = H - 2
        draw.rectangle((X + 3, Y + 3, X + cap, Y + H - 4), fill='#16181f')
        draw.rectangle((X + W - cap - 1, Y + 3, X + W - 4, Y + H - 4), fill='#16181f')
        draw.line((X + cap + 1, Y + 3, X + cap + 1, Y + H - 4), fill='#2a2e39', width=2)
        draw.line((X + W - cap - 2, Y + 3, X + W - cap - 2, Y + H - 4), fill='#2a2e39', width=2)


def _paint_fields_2x(draw, widgets, x0=0, y0=0, include_selected=False):
    """Paint recessed wells and 2x-supersampled captions onto a 2x drawing surface."""
    for kind, field in widgets:
        if kind not in ('text', 'stepper', 'readout'):
            continue
        if kind == 'readout' and field['key'].startswith('row_'):
            continue
        if kind == 'readout' and field['key'] == 'selected' and not include_selected:
            continue
        x = int(field['cx']) - x0
        y = int(field['cy']) - 86 - y0
        if kind in ('stepper', 'readout'):
            if field.get('gate', '').startswith('velocity_mode:'):
                continue
            w, h = int(field['w']), int(field['h'])
            _well(draw, x - w // 2, y - h // 2, w, h, scanlines=True, stepper_cap=(kind == 'stepper'))
        elif kind == 'text' and 'gate' not in field:
            size = 22 * SS
            draw.text((x * SS, y * SS), field['label'], fill='#' + field.get('color', 'e8ebf2'),
                      font=font(size), anchor='mm')


def _render_grid_faceplate(widgets):
    """Build the 1280x628 GRID carbon-black hardware faceplate using 2x supersampling."""
    base, draw = _make_chassis(1280, 628, seed=101, top_col=(22, 23, 27), bot_col=(11, 12, 15),
                               rail_top=False, rail_bot=False, bolts=False)

    # Top hardware nameplate & keycap hint bar (y = 0..27)
    draw.rectangle((2, 2, 1278 * SS - 2, 27 * SS), fill='#14151a')
    draw.line((2, 27 * SS, 1278 * SS - 2, 27 * SS), fill='#07080a', width=2)
    draw.line((2, 27 * SS + 2, 1278 * SS - 2, 27 * SS + 2), fill='#2c2f38', width=1)
    # Recessed header badge under TrackBoy
    draw.rounded_rectangle((16 * SS, 3 * SS, 204 * SS, 24 * SS), radius=4 * SS, fill='#0d0e12', outline='#383545', width=2)
    _draw_stripes(draw, 24 * SS, 7 * SS, height=12 * SS)
    draw.text((124 * SS, 13 * SS), 'TRACKBOY', fill='#f2f4f8', font=font(22 * SS, bold=True), anchor='mm')

    # Shortcut hint pills on top bar
    draw.rounded_rectangle((360 * SS, 4 * SS, 710 * SS, 23 * SS), radius=4 * SS, fill='#0d0e12', outline='#262932', width=2)
    draw.rounded_rectangle((842 * SS, 4 * SS, 1218 * SS, 23 * SS), radius=4 * SS, fill='#0d0e12', outline='#262932', width=2)
    for kind, field in widgets:
        if kind == 'text' and int(field['cy']) == 99 and field['label'] not in ('TrackerBoy', 'TrackBoy'):
            x = int(field['cx']) * SS
            y = (int(field['cy']) - 86) * SS
            size = 22 * SS
            draw.text((x, y), field['label'], fill='#aeb3c0', font=font(size), anchor='mm')

    # Grid bezel & left step row gutter (y = 28..460)
    draw.rounded_rectangle((12 * SS, 28 * SS, 1268 * SS, 461 * SS), radius=5 * SS, fill='#08090c', outline='#2b2e37', width=2)
    draw.rectangle((16 * SS, 30 * SS, 64 * SS, 55 * SS), fill='#171920', outline='#2a2d36', width=1)
    draw.text((40 * SS, 42 * SS), 'ROW', fill='#9da3b2', font=font(22 * SS, bold=True), anchor='mm')
    for row in range(16):
        ry = 60 + row * 25
        fill = '#15171d' if row % 4 == 0 else '#0d0e12'
        edge = '#232732' if row % 4 == 0 else '#15171e'
        draw.rectangle((16 * SS, ry * SS, 64 * SS, (ry + 23) * SS), fill=fill)
        draw.line((16 * SS, (ry + 23) * SS, 64 * SS, (ry + 23) * SS), fill=edge, width=1)

    # Lower hardware bays (y = 461..598)
    # 1. Track Route / Out module (left)
    _draw_card(draw, 16, 461, 550, 540, fill='#121317')
    _draw_vfd_glass(draw, 22, 464, 538, 483, accent='#293b37', scanlines=False)
    draw.rounded_rectangle((17 * SS, 487 * SS, 106 * SS, 536 * SS), radius=4 * SS, fill='#0c1b18', outline='#429684', width=2)
    draw.text((62 * SS, 499 * SS), 'TRACK', fill='#7ce0c8', font=font(22 * SS, bold=True), anchor='mm')
    draw.text((62 * SS, 522 * SS), 'MIDI OUT', fill='#dcf8f0', font=font(22 * SS, bold=True), anchor='mm')

    # 2. Step Monitor 6-channel VFD glass bay (right)
    _draw_card(draw, 554, 461, 1264, 540, fill='#121317')
    _draw_vfd_glass(draw, 558, 464, 1258, 538, accent='#332d3d', scanlines=True)
    slot_accents = ('#b78ce6', '#e9a94f', '#5bc8af', '#e9a94f', '#5bc8af', '#b78ce6')
    for i in range(6):
        sx = (566 + i * 112) * SS
        sx2 = (566 + i * 112 + 108) * SS
        draw.line((sx + 10, 482 * SS, sx2 - 10, 482 * SS), fill=slot_accents[i], width=3)
        if i > 0:
            draw.line((sx - 4, 468 * SS, sx - 4, 516 * SS), fill='#1e212a', width=2)

    # 3. Edit deck (bottom-left) & Entry/Pattern deck (bottom-right)
    _draw_card(draw, 16, 547, 543, 605, fill='#111216')
    draw.line((449 * SS, 551 * SS, 449 * SS, 599 * SS), fill='#252832', width=2)
    _draw_card(draw, 541, 543, 1267, 605, fill='#111216')
    draw.line((651 * SS, 548 * SS, 651 * SS, 599 * SS), fill='#252832', width=2)

    # Bottom engraved rail (y = 608..627)
    draw.rectangle((4, 608 * SS, 1280 * SS - 5, 628 * SS - 5), fill='#0e0f13')
    draw.line((4, 608 * SS, 1280 * SS - 5, 608 * SS), fill='#292c36', width=2)
    _draw_bolt(draw, 16 * SS, 613 * SS, r=6 * SS)
    _draw_bolt(draw, 1264 * SS, 613 * SS, r=6 * SS)

    # Paint all GRID wells + field captions cleanly at 2x (skip row_*, selected, top bar text)
    step_keys = {'pitch', 'velocity', 'gate', 'timing', 'roll_length', 'period'}
    for kind, field in widgets:
        when = field.get('when')
        if when not in (None, 'screen_mode:Grid'):
            continue
        if kind == 'text':
            if int(field['cy']) == 99:
                continue
            x = int(field['cx']) * SS
            y = (int(field['cy']) - 86) * SS
            size = 22 * SS
            draw.text((x, y), field['label'], fill='#' + field.get('color', 'a6abb8'), font=font(size), anchor='mm')
        elif kind in ('stepper', 'readout'):
            key = field['key']
            if key.startswith('row_') or key in ('selected', 'port_status') or key in step_keys:
                continue
            x = int(field['cx']) - int(field['w']) // 2
            y = int(field['cy']) - 86 - int(field['h']) // 2
            _well(draw, x, y, int(field['w']), int(field['h']), scanlines=True, stepper_cap=(kind == 'stepper'))

    return base.convert('RGB').resize((1280, 628), Image.Resampling.LANCZOS)


def _paint_popup(frame, mode, widgets, x0, y0, w, h):
    """Render 2x-supersampled carbon-black Step dock or Track/Tools inspector panel."""
    base, draw = _make_chassis(w, h, seed=179, top_col=(26, 27, 32), bot_col=(13, 14, 18),
                               rail_top=False, rail_bot=False, bolts=False)

    # Panel title header bar (dark graphite with crisp top accent highlight)
    draw.rectangle((2, 2, w * SS - 3, 52 * SS), fill='#1c1e25')
    draw.line((2, 2, w * SS - 3, 2), fill='#6b568a', width=2)
    draw.line((2, 42 * SS, w * SS - 3, 52 * SS), fill='#08090c', width=2)
    _draw_stripes(draw, 16 * SS, 13 * SS, height=16 * SS)
    draw.text((54 * SS, 26 * SS), frame['title'].upper(), fill='#f2f4f8', font=font(22 * SS, bold=True), anchor='lm')

    if mode == 'Step':
        _draw_card(draw, 10, 53, 428, 222, title='Note', accent='orchid', compact=True)
        _draw_card(draw, 434, 53, 830, 222, title='Roll', accent='teal', compact=True)
        _draw_card(draw, 836, 53, w - 10, 222, title='Cycle', accent='amber', compact=True)
        _draw_card(draw, 10, 228, w - 10, h - 8, fill='#101115')
    elif mode == 'Track':
        draw.rectangle((12 * SS, 48 * SS, (w - 12) * SS, 98 * SS), fill='#16181e', outline='#282b34', width=2)
        _draw_card(draw, 12, 104, w - 12, 200, fill='#14161b')
        # Brushed MIDI Out signal badge
        draw.rounded_rectangle((24 * SS, 118 * SS, 178 * SS, 188 * SS), radius=5 * SS,
                               fill='#0c1b18', outline='#4aa893', width=2)
        draw.text((40 * SS, 140 * SS), 'TRACK OUT', fill='#7ce0c8', font=font(22 * SS, bold=True), anchor='lm')
        draw.text((40 * SS, 166 * SS), 'MIDI', fill='#f2f9f7', font=font(22 * SS, bold=True), anchor='lm')
        draw.line((182 * SS, 153 * SS, 220 * SS, 153 * SS), fill='#7ce0c8', width=4)
        draw.polygon(((212 * SS, 146 * SS), (225 * SS, 153 * SS), (212 * SS, 160 * SS)), fill='#7ce0c8')

        _draw_card(draw, 12, 206, w - 12, 296, title='Clock & Defaults', accent='orchid', compact=True)
        _draw_card(draw, 12, 302, w - 12, 492, title='Velocity & Track State', accent='amber', compact=True)
        draw.line((24 * SS, 396 * SS, (w - 24) * SS, 396 * SS), fill='#242730', width=2)
        _draw_card(draw, 12, 502, w - 12, h - 8, fill='#101115')
    else:
        draw.rectangle((12 * SS, 48 * SS, (w - 12) * SS, 98 * SS), fill='#16181e', outline='#282b34', width=2)
        _draw_card(draw, 12, 104, w - 12, 191, title='Scale', accent='orchid', compact=True)
        _draw_card(draw, 12, 192, w - 12, 286, title='Euclid', accent='teal', compact=True)
        _draw_card(draw, 12, 292, w - 12, 492, title='Tools & Pattern Copy', accent='amber', compact=True)
        _draw_vfd_glass(draw, 376, 434, w - 24, 480, accent='#e9a94f', scanlines=False)
        draw.text((390 * SS, 447 * SS), 'Generate fills track steps.',
                  fill='#cfd4df', font=font(22 * SS), anchor='lm')
        draw.text((390 * SS, 471 * SS), 'MIDI mode enables trig cycles.',
                  fill='#cfd4df', font=font(22 * SS), anchor='lm')
        _draw_card(draw, 12, 502, w - 12, h - 8, fill='#101115')

    _paint_fields_2x(draw, widgets, x0, y0, include_selected=(mode == 'Step'))
    return base.convert('RGB').resize((w, h), Image.Resampling.LANCZOS)


def _render_guide_faceplate(widgets):
    base, draw = _make_chassis(1280, 628, seed=197, top_col=(22, 23, 27), bot_col=(11, 12, 15),
                               rail_top=False, rail_bot=False, bolts=False)
    draw.rectangle((2, 2, 1278 * SS - 2, 42 * SS), fill='#1c1e25')
    draw.line((2, 42 * SS, 1278 * SS - 2, 42 * SS), fill='#08090c', width=2)
    _draw_stripes(draw, 24 * SS, 13 * SS, height=16 * SS)
    draw.text((64 * SS, 22 * SS), 'TRACKBOY  /  QUICK GUIDE', fill='#f2f4f8',
              font=font(22 * SS, bold=True), anchor='lm')
    _draw_card(draw, 16, 52, 615, 496, title='MPC touch', accent='orchid', header_h=32, title_size=22)
    _draw_card(draw, 627, 52, 1264, 496, title='Mac keyboard  /  helper 0.4.0', accent='teal', header_h=32, title_size=22)
    _draw_card(draw, 16, 508, 1264, 592, title='Native mode', accent='amber', header_h=32, title_size=22)
    for kind, field in widgets:
        if kind != 'text':
            continue
        x, y = int(field['cx']), int(field['cy']) - 86
        colour = field.get('color', 'edf0f7')
        size = 22 * SS
        draw.text((x * SS, y * SS), field['label'], fill='#' + colour,
                  font=font(size, bold=colour in ('cda9f4', '85e8d0')), anchor='lm')
    return base.convert('RGB').resize((1280, 628), Image.Resampling.LANCZOS)


def _draw_button(w, h, label, variant='neutral', active=False):
    """Render a 2x-supersampled carbon-black hardware keycap button."""
    W, H = w * SS, h * SS
    im = Image.new('RGBA', (W, H), (14, 15, 19, 255))
    draw = ImageDraw.Draw(im)

    palettes = {
        'neutral': (('#533c6f', '#3d2c52', '#c8a3f5', '#9672c2', '#d7b9fa') if active else
                    ('#20222a', '#16181e', '#323642', '#424756', None)),
        'select':  (('#46335e', '#332445', '#be9ce8', '#b78ce6', '#d7b9fa') if active else
                    ('#20222a', '#16181e', '#323642', '#424756', None)),
        'teal':    (('#236d5e', '#174e43', '#85e8d0', '#6bcab4', '#9ef5df') if active else
                    ('#14352f', '#0e2622', '#3c8575', '#4b9c8a', '#5bc8af')),
        'danger':  (('#662935', '#491d26', '#df7d8d', '#b85c6b', '#f28c9c') if active else
                    ('#26161b', '#1b1014', '#63343f', '#572d37', '#c45c6b')),
    }
    top_col, bot_col, outline, spec, led = palettes[variant]
    rad = 4 * SS

    # Recessed socket & keycap body gradient
    draw.rounded_rectangle((0, 0, W - 1, H - 1), radius=rad, fill='#090a0d')
    grad = Image.linear_gradient('L').resize((W, H), Image.Resampling.BILINEAR)
    body = Image.composite(Image.new('RGBA', (W, H), bot_col), Image.new('RGBA', (W, H), top_col), grad)
    mask = Image.new('L', (W, H), 0)
    ImageDraw.Draw(mask).rounded_rectangle((2, 2, W - 3, H - 3), radius=max(2, rad - 1), fill=255)
    im.paste(body, (0, 0), mask)

    draw = ImageDraw.Draw(im)
    draw.rounded_rectangle((2, 2, W - 3, H - 3), radius=max(2, rad - 1), outline=outline, width=2)
    draw.line((rad + 2, 4, W - rad - 3, 4), fill=spec, width=2)
    if led:
        bar_w = min(18 * SS, max(8 * SS, W // 5))
        draw.line((rad + 6, 8, rad + 6 + bar_w, 8), fill=led, width=3)

    sz = 22 * SS
    draw.text((W / 2, H / 2), label, fill='#f5f7fa' if active else '#dfe3ec', font=font(sz, bold=True), anchor='mm')
    return im.convert('RGB').resize((w, h), Image.Resampling.LANCZOS)


def _draw_segment(w, h, label, active=False, accent='#b78ce6'):
    """Render a 2x-supersampled matte-black tactile segmented switch option."""
    W, H = w * SS, h * SS
    im = Image.new('RGBA', (W, H), (11, 12, 15, 255))
    top_col, bot_col = ('#46335e', '#332445') if active else ('#1c1e26', '#14161c')
    grad = Image.linear_gradient('L').resize((W, H), Image.Resampling.BILINEAR)
    body = Image.composite(Image.new('RGBA', (W, H), bot_col), Image.new('RGBA', (W, H), top_col), grad)
    mask = Image.new('L', (W, H), 0)
    ImageDraw.Draw(mask).rounded_rectangle((2, 2, W - 3, H - 3), radius=3 * SS, fill=255)
    im.paste(body, (0, 0), mask)

    draw = ImageDraw.Draw(im)
    draw.rounded_rectangle((2, 2, W - 3, H - 3), radius=3 * SS,
                           outline='#be9ce8' if active else '#2f333f', width=2)
    if active:
        draw.line((4 * SS, 5, W - 4 * SS, 5), fill=accent, width=4)
    else:
        draw.line((4 * SS, 4, W - 4 * SS, 4), fill='#2a2d37', width=2)

    sz = 22 * SS
    draw.text((W / 2, H / 2 + (1 if active else 0)), label,
              fill='#f5f7fa' if active else '#a2a7b5', font=font(sz, bold=True), anchor='mm')
    return im.convert('RGB').resize((w, h), Image.Resampling.LANCZOS)


def _draw_arrow(w, h, direction='prev'):
    """Render a 2x-supersampled stepper arrow nudge cap."""
    W, H = w * SS, h * SS
    im = Image.new('RGBA', (W, H), (12, 13, 16, 255))
    grad = Image.linear_gradient('L').resize((W, H), Image.Resampling.BILINEAR)
    body = Image.composite(Image.new('RGBA', (W, H), '#14161b'), Image.new('RGBA', (W, H), '#20232b'), grad)
    mask = Image.new('L', (W, H), 0)
    ImageDraw.Draw(mask).rounded_rectangle((1, 1, W - 2, H - 2), radius=3 * SS, fill=255)
    im.paste(body, (0, 0), mask)
    draw = ImageDraw.Draw(im)
    draw.rounded_rectangle((1, 1, W - 2, H - 2), radius=3 * SS, outline='#323642', width=2)
    draw.line((4, 3, W - 5, 3), fill='#434857', width=2)

    cx, cy = W // 2, H // 2
    d = 5 * SS
    pts = [(cx + 2 * SS, cy - d), (cx - 3 * SS, cy), (cx + 2 * SS, cy + d)] if direction == 'prev' else [
        (cx - 2 * SS, cy - d), (cx + 3 * SS, cy), (cx - 2 * SS, cy + d)]
    draw.line(pts, fill='#cfd4df', width=4, joint='curve')
    return im.convert('RGB').resize((w, h), Image.Resampling.LANCZOS)


def _draw_tile(w, h, kind='off'):
    """Render 2x-supersampled tracker grid/header/beat sprite tiles."""
    W, H = w * SS, h * SS
    gutter = 3 * SS
    cw = W - gutter
    if kind == 'header_on':
        grad = Image.linear_gradient('L').resize((W, H), Image.Resampling.BILINEAR)
        im = Image.composite(Image.new('RGB', (W, H), '#4c2f72'), Image.new('RGB', (W, H), '#6c449e'), grad)
    elif kind == 'header_off':
        grad = Image.linear_gradient('L').resize((W, H), Image.Resampling.BILINEAR)
        im = Image.composite(Image.new('RGB', (W, H), '#12141a'), Image.new('RGB', (W, H), '#191b22'), grad)
    elif kind == 'on':
        grad = Image.linear_gradient('L').resize((W, H), Image.Resampling.BILINEAR)
        im = Image.composite(Image.new('RGB', (W, H), '#7a4eb2'), Image.new('RGB', (W, H), '#5e3a8c'), grad)
    elif kind == 'beat':
        im = Image.new('RGB', (W, H), '#15171e')
    else:
        im = Image.new('RGB', (W, H), '#0d0e12')

    draw = ImageDraw.Draw(im)
    draw.rectangle((cw, 0, W - 1, H - 1), fill='#08090c')
    draw.line((cw + 2, 0, cw + 2, H - 1), fill='#1e2029', width=2)

    if kind == 'header_on':
        draw.rectangle((0, 0, cw - 1, 3), fill='#e4c8ff')
        draw.line((0, 4, 0, H - 3), fill='#8b60c2', width=2)
        draw.line((cw - 1, 4, cw - 1, H - 3), fill='#8b60c2', width=2)
        draw.line((0, H - 2, cw - 1, H - 2), fill='#9d72d6', width=3)
    elif kind == 'header_off':
        draw.line((0, 0, cw - 1, 0), fill='#2a2d38', width=2)
        draw.line((0, H - 2, cw - 1, H - 2), fill='#373b48', width=2)
    elif kind == 'on':
        draw.rectangle((0, 0, cw - 1, H - 1), outline='#e2c4ff', width=3)
        draw.rectangle((3, 3, cw - 4, H - 4), outline='#b488eb', width=2)
        draw.rectangle((2, 2, 7, H - 3), fill='#edd8ff')
    elif kind == 'beat':
        draw.line((0, 0, cw - 1, 0), fill='#252934', width=2)
        draw.line((0, H - 1, cw - 1, H - 1), fill='#111319', width=1)
    else:
        draw.line((0, H - 1, cw - 1, H - 1), fill='#15171e', width=1)

    return im.resize((w, h), Image.Resampling.LANCZOS)


def _render_sounds_tile():
    width, height = 270, 110
    img, draw = _make_chassis(width, height, rail_top=False, rail_bot=False, bolts=False)
    wordmark = json.loads((here / 'trackboy-wordmark.json').read_text())
    source_width, source_height = wordmark['size']
    logo_width = 232 * SS
    scale = logo_width / source_width
    mask = Image.new('L', (logo_width, round(source_height * scale)), 0)
    logo = ImageDraw.Draw(mask)
    for fill, outlines in ((255, wordmark['shapes']), (0, wordmark['holes'])):
        for outline in outlines:
            logo.polygon([(round(x * scale), round(y * scale)) for x, y in outline], fill=fill)
    img.paste('#edf0f6', (19 * SS, 19 * SS), mask)
    draw.text((20 * SS, 74 * SS), 'TRACKER SEQUENCER', fill='#cda9f4', font=font(11 * SS), anchor='lm')

    _draw_vfd_glass(draw, 166, 53, 252, 94, accent='#b78ce6')
    steps = (('C-3', 'G-4', '---'), ('---', '---', '---'), ('E-3', 'B-4', 'C-5'))
    for row, cells in enumerate(steps):
        y = 58 + row * 10
        for column, note in enumerate(cells):
            x = 172 + column * 25
            selected = (row, column) == (2, 1)
            fill = '#64438c' if selected else '#1b1d26' if row % 2 == 0 else '#101117'
            draw.rectangle((x * SS, y * SS, (x + 24) * SS, (y + 9) * SS), fill=fill)
            draw.text(((x + 12) * SS, (y + 5) * SS), note, font=font(9 * SS, bold=True),
                      fill='#f1e6ff' if note != '---' else '#666778', anchor='mm')
    return img.convert('RGB').resize((width, height), Image.Resampling.LANCZOS)


def _render_trackedit_icon():
    image = Image.new('RGBA', (128, 128))
    draw = ImageDraw.Draw(image)
    draw.ellipse((1, 1, 126, 126), fill='#523779', outline='#cda9f4', width=4)
    for row in range(3):
        for col in range(3):
            x, y = 25 + col * 27, 30 + row * 24
            colour = '#5bc8af' if (col, row) == (0, 1) else '#805ba8'
            draw.rounded_rectangle((x, y, x + 22, y + 18), radius=3, fill=colour)
    draw.polygon(((36, 56), (71, 56), (71, 43), (100, 64), (71, 85),
                  (71, 72), (36, 72)), fill='white')
    return image.resize((64, 64), Image.Resampling.LANCZOS)


browser_images = skin / 'browser_images'
browser_images.mkdir(exist_ok=True)
_render_sounds_tile().save(browser_images / 'soundsmode.png', optimize=True)
_render_trackedit_icon().save(browser_images / 'trackedit.png', optimize=True)

# Parse layout tabs once for background generation and popup/rule splicing.
layout = []
tab_names = []
for line in (here / 'layout.conf').read_text().splitlines():
    if line.startswith('[tab '):
        tab_names.append(line[5:-1].strip())
        layout.append([])
    elif line and not line.startswith('theme_') and layout:
        parts = shlex.split(line)
        if parts[0] in ('text', 'frame', 'readout', 'stepper', 'button', 'enum_h'):
            layout[-1].append((parts[0], dict(part.split('=', 1) for part in parts[1:])))

count = 0
for path in skin.glob('sh_tile_*x*_*.png'):
    m = re.fullmatch(r'sh_tile_(\d+)x(\d+)_(on|off)\.png', path.name)
    if not m:
        continue
    w, h, state = int(m[1]), int(m[2]), m[3]
    if h not in (24, 25):
        continue
    header = h == 25
    tile_kind = f'header_{state}' if header else state
    _draw_tile(w, h, tile_kind).save(path)
    if not header and state == 'off':
        _draw_tile(w, h, 'beat').save(path.with_name(path.name.replace('_off.png', '_beat.png')))
    count += 1
if count < 4:
    raise SystemExit('Missing tracker tiles')

grid_index = tab_names.index('GRID') if 'GRID' in tab_names else None
grid_bg = None

for number, widgets in enumerate(layout):
    path = skin / f'sh_bg_{number}.png'
    if number == grid_index:
        grid_bg = _render_grid_faceplate(widgets)
        grid_bg.save(path)
    elif tab_names[number] == 'GUIDE':
        _render_guide_faceplate(widgets).save(path)
    else:
        with Image.open(path) as source:
            im = source.convert('RGB')
        im.save(path)

tui_path = skin / 'TUI.json'
tui = json.loads(tui_path.read_text())
definitions = tui['pageData']['componentDefinitions']['localComponentDefinitions']
defs = {x['key']: x['value'] for x in definitions}
pages = [(0, defs['GRID|GRID']['componentsData'])]


def visibility(spec):
    name, value = spec.split(':', 1)
    options = parameters[params[name]]['options']
    index = int(value) if value.isdecimal() else options.index(value)
    return f'IndexedEnabling/{index}/{len(options)}/Parameter {params[name]}'


# Mark every fourth row, then separate passive artwork/text from touch & focus targets.
beat_variants = {}
for _, page in pages:
    for placed in page:
        match = re.fullmatch(r'cell (\d+)', placed['componentData']['name'])
        if not match or ((int(match[1]) - 1) // 8) % 4:
            continue
        old = placed['componentData']['type']
        if old not in beat_variants:
            variant = deepcopy(defs[old])
            btn = next(p['componentData']['data'] for p in variant['componentsData'] if p['componentData']['type'] == 'Button')
            btn['offImage'] = btn['offImage'].replace('_off.png', '_beat.png')
            beat_variants[old] = old + '_beat'
            definitions.append({'key': beat_variants[old], 'value': variant})
            defs[beat_variants[old]] = variant
        placed['componentData']['type'] = beat_variants[old]

variants = {}
for _, page in pages:
    for placed in list(page):
        match = re.fullmatch(r'(cell|head) (\d+)', placed['componentData']['name'])
        if not match:
            continue
        kind, number = match[1], int(match[2])
        original = placed['componentData']['type']
        variant_key = (original, kind)
        if variant_key not in variants:
            original_def = defs[original]
            active = deepcopy(original_def)
            button = next(p['componentData']['data'] for p in active['componentsData'] if p['componentData']['type'] == 'Button')
            on_image, off_image = button['onImage'], button['offImage']
            with Image.open(skin / off_image) as source:
                size = source.size
            hit = f'sh_hit_{size[0]}x{size[1]}.png'
            Image.new('RGBA', size, (0, 0, 0, 1)).save(skin / hit)
            button['onImage'] = button['offImage'] = hit
            button['handleName'] = 'Data' if kind == 'cell' else 'Tap'
            active['componentsData'] = [p for p in active['componentsData'] if p['componentData']['type'] != 'Label']
            for action in active['actions']:
                if action.get('handleName') == 'Data':
                    action['handleName'] = 'Tap'
            double = deepcopy(active['actions'][0])
            double['onAction'] = 'Double Click'
            double['handler'] = 'Toggle Switch'
            double['handleName'] = 'Popup'
            active['actions'].append(double)
            active_name = original + '_' + kind + '_wheel_popup'
            definitions.append({'key': active_name, 'value': active})
            defs[active_name] = active
            passive = deepcopy(original_def)
            passive['actions'] = []
            passive['ignoreMousePresses'] = True
            passive['componentsData'] = [p for p in passive['componentsData'] if p['componentData']['type'] == 'Label']
            passive_name = original + '_passive_label'
            definitions.append({'key': passive_name, 'value': passive})
            defs[passive_name] = passive
            variants[variant_key] = active_name, passive_name, off_image, on_image
        active_name, passive_name, off_image, on_image = variants[variant_key]
        placed['componentData']['type'] = active_name
        if kind == 'cell':
            placed['bounds']['acceptsHWFocus'] = 'Yes'
        mapping = placed['handle remapping']['map']
        data = next(m for m in mapping if m['key'] == 'Data')
        target = data['value']
        mapping.append({'key': 'Tap', 'value': target})
        if kind == 'cell':
            data['value'] = f'Parameter {params["row_cursor"]}'
        mapping.append({'key': 'Popup', 'value': f'Parameter {params["popup_step" if kind == "cell" else "popup_track"]}'})
        index = page.index(placed)
        for state, image in enumerate((off_image, on_image)):
            indicator = deepcopy(placed)
            indicator['componentData'] = {
                'version': 1, 'name': f'{kind} {number} image {state}', 'type': 'Image',
                'data': {'version': 2, 'imageType': 'Regular', 'colour': '0', 'image': image},
            }
            indicator['handle remapping']['map'] = []
            indicator['bounds']['acceptsHWFocus'] = 'No'
            indicator['bounds']['additionalInvalidatingHandles'] = [f'IndexedEnabling/{state}/2/{target}']
            page.insert(index, indicator)
            index += 1
        label = deepcopy(placed)
        label['componentData']['name'] = f'{kind} {number} passive label'
        label['componentData']['type'] = passive_name
        label['handle remapping']['map'] = [{'key': 'Data', 'value': target}]
        label['bounds']['acceptsHWFocus'] = 'No'
        label['bounds']['additionalInvalidatingHandles'] = []
        page.insert(index, label)

dock_tap_defs = {}
for _, page in pages:
    for placed in list(page):
        cd = placed['componentData']
        match = re.fullmatch(r'(cell|head) (\d+)', cd['name'])
        if not match:
            continue
        kind, number = match[1], int(match[2])
        modes = ('Step', 'Track', 'Tools') if kind == 'head' and number <= 3 else ('Step',)
        if kind == 'cell' and number > 80:
            continue
        original = cd['type']
        if original not in dock_tap_defs:
            native = deepcopy(defs[original])
            native['actions'] = [a for a in native['actions'] if a['handleName'] != 'Popup']
            dock_tap_defs[original] = original + '_dock_tap'
            definitions.append({'key': dock_tap_defs[original], 'value': native})
        for mode in modes:
            target = deepcopy(placed)
            target['componentData']['name'] = f'{kind} {number} tap in {mode}'
            target['componentData']['type'] = dock_tap_defs[original]
            target['bounds']['additionalInvalidatingHandles'] = [visibility(f'screen_mode:{mode}')]
            target['handle remapping']['map'] = [m for m in target['handle remapping']['map'] if m['key'] != 'Popup']
            page.append(target)

# The grid uses the derived touch and passive-label definitions above.
# Drop the original combined list definitions with their label over the button.
list_originals = {original for original, _ in variants}
definitions[:] = [definition for definition in definitions if definition['key'] not in list_originals]

# Let values use the full gap between the larger arrow buttons.
for key, definition in defs.items():
    if not key.startswith('shStepText_'):
        continue
    focus, value = definition['componentsData']
    value['bounds']['bounds'] = focus['bounds']['bounds']
    value['componentData']['data']['textStyle']['justification'] = 'horizontallyCentred verticallyCentred'

# Range values can span three-digit endpoints. Draw them above the arrows
# while keeping the same central tap, wheel focus and parameter bindings.
range_captions = {f'Parameter {params["page"]}': 'Rows range',
                  f'Parameter {params["group"]}': 'Tracks range'}
for _, page in pages:
    for placed in list(page):
        key = placed['componentData']['type']
        if not key.startswith('shStepText_'):
            continue
        mapping = {item['key']: item['value'] for item in placed['handle remapping']['map']}
        if mapping['Data'] not in range_captions:
            continue
        definition = defs[key]
        focus, value = definition['componentsData']
        tap_key = key + '_range'
        if tap_key not in defs:
            tap = deepcopy(definition)
            tap['componentsData'] = [deepcopy(focus)]
            definitions.append({'key': tap_key, 'value': tap})
            defs[tap_key] = tap
        placed['componentData']['type'] = tap_key
        caption = deepcopy(value)
        caption['componentData']['name'] = range_captions[mapping['Data']]
        x, y, _, _ = map(int, placed['bounds']['bounds'].split())
        caption['bounds']['bounds'] = f'{x + 11} {y - 25} 90 26'
        caption['handle remapping']['map'] = [{'key': 'Text', 'value': mapping['Text']}]
        caption['bounds']['additionalInvalidatingHandles'] = placed['bounds']['additionalInvalidatingHandles']
        background = next(part for part in page if part['componentData']['name'] == 'Mode'
                          and part['bounds']['additionalInvalidatingHandles'] ==
                          caption['bounds']['additionalInvalidatingHandles'])
        page.insert(page.index(background) + 1, caption)

# Tap-to-edit bottom readouts: NOTE, VEL, GATE, TIMING, ROLL and CYCLE become touch + data-wheel
# targets that edit the same parameter as the Step popup stepper. They reuse the stepper's own
# "Mouse Down -> Q-Link" action (tap, then drag) and Focus child, so the wheel follows the focus.
EDITABLE_READOUTS = {params[k] for k in ('pitch', 'velocity', 'gate', 'timing', 'roll_length', 'period')}
stepper_text = next(v for k, v in defs.items() if k.startswith('shStepText_'))
stepper_mouse = next(a for a in stepper_text['actions'] if a['onAction'] == 'Mouse Down')
stepper_focus = next(c for c in stepper_text['componentsData'] if c['componentData']['type'] == 'Focus')
edit_defs = {}
for _, page in pages:
    for placed in page:
        cd = placed['componentData']
        if not cd['type'].startswith('shReadout') or cd['type'].endswith('_edit'):
            continue
        mapping = placed['handle remapping']['map']
        if len(mapping) != 1 or mapping[0]['key'] != 'Data' or \
                int(mapping[0]['value'].rsplit(' ', 1)[1]) not in EDITABLE_READOUTS:
            continue
        original = cd['type']
        if original not in edit_defs:
            variant = deepcopy(defs[original])
            variant['actions'] = [deepcopy(stepper_mouse)]
            variant['ignoreMousePresses'] = False
            width, height = map(float, placed['bounds']['bounds'].split()[2:])
            focus = deepcopy(stepper_focus)
            focus['componentData']['data'].update({'outlineColour': 'ffc89ef7', 'outlineThickness': 2.0,
                                                   'backgroundColour': '33c89ef7', 'backgroundInset': 1.0})
            focus['bounds']['bounds'] = f'0 0 {width:g} {height:g}'
            variant['componentsData'].insert(0, focus)
            edit_defs[original] = original + '_edit'
            definitions.append({'key': edit_defs[original], 'value': variant})
            defs[edit_defs[original]] = variant
        cd['type'] = edit_defs[original]
        placed['bounds']['acceptsHWFocus'] = 'Yes'

for _, page in pages:
    for placed in page:
        name = placed['componentData'].get('name', '')
        if name in ('COPY', 'PASTE', 'UNDO', 'REDO', 'CLR STEP', 'CLR TRK', 'SELECT') and any(
            h == f'IndexedEnabling/0/4/Parameter {params["screen_mode"]}'
            for h in placed['bounds']['additionalInvalidatingHandles']
        ):
            placed['bounds']['acceptsHWFocus'] = 'No'


def _draw_bridge_banner(w=1050, h=24):
    """Render 2x-supersampled amber top-bar banner shown when clip-bridge is absent."""
    img = Image.new('RGBA', (w * SS, h * SS), (0, 0, 0, 0))
    draw = ImageDraw.Draw(img)
    draw.rounded_rectangle(
        (1, 1, w * SS - 2, h * SS - 2),
        radius=4 * SS, fill='#281808', outline='#e9a94f', width=2,
    )
    _draw_stripes(draw, 10 * SS, 5 * SS, height=13 * SS, colors=('#e9a94f', '#ffd285', '#e9a94f'))
    _draw_stripes(draw, (w - 24) * SS, 5 * SS, height=13 * SS, colors=('#e9a94f', '#ffd285', '#e9a94f'))
    draw.text(
        ((w // 2) * SS, (h // 2) * SS),
        'CLIP BRIDGE UNAVAILABLE  ·  MIDI MODE',
        fill='#ffe2ad', font=font(22 * SS, bold=True), anchor='mm',
    )
    return img.resize((w, h), Image.Resampling.LANCZOS)


def popup_matte(component, mode, panel_y):
    matte = deepcopy(component)
    matte['bounds']['bounds'] = '0 0 1280 628'
    file = f'tb_matte_{mode.lower()}.png'
    matte['componentData']['name'] = 'Popup matte'
    matte['componentData']['data']['image'] = file
    image = Image.new('RGBA', (1280, 628), (7, 8, 10, 14))
    first_hidden_row = panel_y + 1 if mode == 'Step' else 460
    ImageDraw.Draw(image).rectangle((0, first_hidden_row, 1279, 627), fill=(6, 7, 9, 224))
    image.save(skin / file)
    return matte


for page_no, page in pages:
    mode_images = []
    for component in list(page):
        cd = component['componentData']
        if cd['type'] != 'Image' or cd['name'] != 'Mode':
            continue
        handles = component['bounds']['additionalInvalidatingHandles']
        hit = next((re.fullmatch(r'IndexedEnabling/([0123])/4/Parameter (\d+)', h)
                    for h in handles if re.fullmatch(r'IndexedEnabling/([0123])/4/Parameter (\d+)', h)), None)
        if not hit or int(hit[2]) != params['screen_mode']:
            continue
        if hit[1] == '0':
            x0, y0, mw, mh = map(lambda v: int(float(v)), component['bounds']['bounds'].split())
            grid_bg.crop((x0, y0, x0 + mw, y0 + mh)).save(skin / cd['data']['image'])
            continue
        mode = {'1': 'Step', '2': 'Track', '3': 'Tools'}[hit[1]]
        widgets = [(kind, field) for kind, field in layout[page_no] if field.get('when') == f'screen_mode:{mode}']
        frame = next(field for kind, field in widgets if kind == 'frame')
        x0, y0, fw, fh = (int(frame[key]) for key in ('x', 'y', 'w', 'h'))
        y0 -= 86
        component['bounds']['bounds'] = f'{x0} {y0} {fw} {fh}'
        _paint_popup(frame, mode, widgets, x0, y0, fw, fh).save(skin / cd['data']['image'])
        mode_images.extend((popup_matte(component, mode, y0), component))
        page.remove(component)
    first_popup = next(i for i, c in enumerate(page) if any(
        h in tuple(f'IndexedEnabling/{idx}/4/Parameter {params["screen_mode"]}' for idx in (1, 2, 3))
        for h in c['bounds']['additionalInvalidatingHandles']))
    if 'bridge_missing' in params and mode_images:
        banner_file = 'tb_bridge_banner.png'
        _draw_bridge_banner(1050, 24).save(skin / banner_file)
        banner = deepcopy(mode_images[0])
        banner['bounds']['bounds'] = '214 2 1050 24'
        banner['bounds']['acceptsHWFocus'] = 'No'
        banner['bounds']['additionalInvalidatingHandles'] = [
            f'IndexedEnabling/1/2/Parameter {params["bridge_missing"]}'
        ]
        banner['handle remapping']['map'] = []
        banner['componentData'] = {
            'version': 1, 'name': 'Bridge missing banner', 'type': 'Image',
            'data': {'version': 2, 'imageType': 'Regular', 'colour': '0', 'image': banner_file},
        }
        page.insert(first_popup, banner)
        first_popup += 1
    for offset, component in enumerate(mode_images):
        page.insert(first_popup + offset, component)
    if len(mode_images) != 6:
        raise SystemExit('Missing step dock or track inspector artwork')

with Image.open(skin / 'sh_btn_cycle_btn_1_1_off.png') as source:
    Image.new('RGBA', source.size, (255, 255, 255, 1)).save(skin / 'sh_cycle_touch.png')
for _, page in pages:
    for i in range(1, 5):
        key = f'shTrig_cycle_btn_{i}_{i}'
        definition = defs[key]
        button = next(p['componentData']['data'] for p in definition['componentsData'] if p['componentData']['type'] == 'Button')
        button['onImage'] = button['offImage'] = 'sh_cycle_touch.png'
        matches = [c for c in page if c['componentData']['type'] == key]
        if len(matches) != 1:
            raise SystemExit(f'Missing cycle trigger {i}')
        target = matches[0]
        for state in ('off', 'on'):
            indicator = deepcopy(target)
            indicator['componentData'] = {
                'version': 1, 'name': f'Cycle {i} {state}', 'type': 'Image',
                'data': {'version': 2, 'imageType': 'Regular', 'colour': '0', 'image': f'sh_btn_cycle_btn_{i}_{i}_{state}.png'},
            }
            indicator['handle remapping']['map'] = []
            indicator['bounds']['acceptsHWFocus'] = 'No'
            indicator['bounds']['additionalInvalidatingHandles'].append(
                f'IndexedEnabling/{int(state == "on")}/2/Parameter {params[f"cycle_{i}"]}')
            page.insert(page.index(target), indicator)

with Image.open(skin / 'sh_btn_select_mode_SELECT_off.png') as source:
    Image.new('RGBA', source.size, (255, 255, 255, 1)).save(skin / 'sh_select_touch.png')
for _, page in pages:
    key = 'shTrig_select_mode_SELECT'
    definition = defs[key]
    button = next(p['componentData']['data'] for p in definition['componentsData'] if p['componentData']['type'] == 'Button')
    button['onImage'] = button['offImage'] = 'sh_select_touch.png'
    matches = [c for c in page if c['componentData']['type'] == key]
    if len(matches) != 1:
        raise SystemExit('Missing SELECT button')
    target = matches[0]
    for state in ('off', 'on'):
        indicator = deepcopy(target)
        indicator['componentData'] = {
            'version': 1, 'name': f'SELECT {state}', 'type': 'Image',
            'data': {'version': 2, 'imageType': 'Regular', 'colour': '0', 'image': f'sh_btn_select_mode_SELECT_{state}.png'},
        }
        indicator['handle remapping']['map'] = []
        indicator['bounds']['acceptsHWFocus'] = 'No'
        indicator['bounds']['additionalInvalidatingHandles'].append(
            f'IndexedEnabling/{int(state == "on")}/2/Parameter {params["select_mode"]}')
        page.insert(page.index(target), indicator)

# Keep radio captions and their value strings tied to the locked VST parameters.
enum_keys = {field['key'] for widgets in layout for kind, field in widgets if kind == 'enum_h'}
page = tui['pageData']
page['replacementStrings'] = [
    {'key': f'Parameter {index}', 'value': param['options']}
    for index, param in enumerate(parameters) if param['key'] in enum_keys
]
tui['pageData'] = {key: page[key] for key in
                   ('version', 'componentDefinitions', 'replacementStrings', 'info', 'tabs')}

tui_path.write_text(json.dumps(tui, indent=2) + '\n')

# 2x-supersampled buttons, segmented switches, and stepper arrow keycaps.
button_labels = {
    (field['key'], field['label'])
    for widgets in layout
    for kind, field in widgets
    if kind == 'button'
}
for key, label in button_labels:
    slug = ''.join(c if c.isalnum() else '_' for c in label).strip('_') or 'x'
    variant = ('select' if key == 'select_mode' else 'teal' if key == 'eu_generate' else
               'danger' if key in ('clear_track', 'defaults') else 'neutral')
    for image in skin.glob(f'sh_btn_{key}_{slug}_*.png'):
        if not (image.stem.endswith('_on') or image.stem.endswith('_off')):
            continue
        with Image.open(image) as source:
            bw, bh = source.size
        _draw_button(bw, bh, label, variant=variant, active=image.stem.endswith('_on')).save(image)

seg_labels = {
    'track_page': ('TRACK', 'TOOLS'),
    'advance_mode': ('HOLD', 'ADV'),
    'key_scope': ('TRACK', 'GLOBAL'),
    'eu_layer': ('OVER', 'LAYER'),
    'bridge_mode': ('NATIVE', 'MIDI'),
    'velocity_mode': ('REC', 'SCALE', 'FIXED'),
}
for image in [p for name in ('advance_mode', 'mute', 'follow', 'audition', 'key_scope', 'input_scale', 'eu_layer',
                             'bridge_mode', 'velocity_mode', 'track_page')
              for p in skin.glob(f'sh_seg_{name}_*.png')]:
    if not (image.stem.endswith('_on') or image.stem.endswith('_off')):
        continue
    with Image.open(image) as source:
        sw, sh = source.size
    active = image.stem.endswith('_on')
    match = re.match(r'^sh_seg_(.+)_(\d+)_(?:on|off)$', image.stem)
    if not match:
        continue
    name, idx = match[1], int(match[2])
    labels = seg_labels.get(name, ('OFF', 'ON'))
    label = labels[idx] if idx < len(labels) else ('ON' if idx else 'OFF')
    accent = ('#5bc8af' if label in ('ON', 'GLOBAL', 'ADV', 'NATIVE') else
              '#e9a94f' if label in ('SCALE', 'FIXED', 'MIDI') else '#b78ce6')
    _draw_segment(sw, sh, label, active=active, accent=accent).save(image)

for image in skin.glob('sh_arrow_*.png'):
    with Image.open(image) as source:
        aw, ah = source.size
    _draw_arrow(aw, ah, 'prev' if '_prev' in image.stem else 'next').save(image)

print('Tracker skin: unified GRID, 2x hardware chassis, fixed inspectors')

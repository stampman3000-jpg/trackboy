#!/usr/bin/env python3
"""Draw concept screens from scratch, at the MPC One's 1280x800 resolution.

The mockups are illustrative and do not alter the installed plugin. They use
Titillium Web and Roboto, the two live fonts established by the Open MPC probe.
"""
import os
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

HERE = Path(__file__).resolve().parent
_default_fonts = Path(os.environ.get("MPC_VST", "/tmp/open-mpc-vst-plugins")) / "tools" / "html_art" / "fonts"
TITILLIUM = Path(os.environ.get("TRACKERBOY_SKIN_FONT_DIR", _default_fonts))
ROBOTO = Path(os.environ.get("TRACKERBOY_ROBOTO", str(TITILLIUM / "Roboto-VariableFont_wdth_wght.ttf")))

C = {
    'host': '#171717', 'host_line': '#373737', 'bg': '#080609', 'cell': '#161419',
    'beat': '#302b32', 'selected': '#604674', 'heading': '#252029', 'gutter': '#030205',
    'ink': '#e9dfec', 'dim': '#aba0b2', 'accent': '#c6a1df', 'line': '#493956',
    'button': '#20172a', 'button_alt': '#100e14', 'active': '#735184', 'red': '#f02f63',
    'popup': '#211a26', 'panel': '#171219', 'yellow': '#d5bd84',
}


def face(family, size, bold=False):
    if family == 'titillium':
        path = TITILLIUM / ('TitilliumWeb-SemiBold.ttf' if bold else 'TitilliumWeb-Regular.ttf')
        return ImageFont.truetype(str(path), size)
    font = ImageFont.truetype(str(ROBOTO), size)
    if bold:
        font.set_variation_by_name('Medium')
    return font


def text(draw, xy, value, font, color='ink', anchor=None):
    draw.text(xy, value, font=font, fill=C.get(color, color), anchor=anchor)


def centered(draw, box, value, font, color='ink'):
    x, y, w, h = box
    draw.text((x + w / 2, y + h / 2), value, font=font, fill=C.get(color, color), anchor='mm')


def button(draw, box, value, style, family, selected=False, font_size=17):
    x, y, w, h = box
    if style == 'solid':
        draw.rounded_rectangle((x, y, x+w, y+h), radius=2,
                               fill=C['active'] if selected else C['button'])
        draw.line((x, y+h, x+w, y+h), fill=C['accent'] if selected else C['line'], width=1)
    else:
        draw.rounded_rectangle((x, y, x+w, y+h), radius=3,
                               fill=C['button'] if selected else C['button_alt'],
                               outline=C['accent'] if selected else C['line'], width=1)
        if selected:
            draw.rectangle((x+1, y+h-3, x+w-1, y+h-1), fill=C['accent'])
    centered(draw, box, value, face(family, font_size, True), 'ink' if selected else 'dim')


NOTES = [
    {0:('C2',100), 2:('E2',96), 4:('G2',110), 6:('B2',86), 8:('D3',102), 10:('F3',91), 12:('A3',100), 14:('C4',105)},
    {0:('G2',100), 2:('B2',104), 4:('D3',96), 6:('F3',96), 8:('A3',92), 10:('C4',104), 12:('E4',90), 14:('G4',110)},
    {0:('D4',92), 2:('F4',101), 4:('F#3',96), 6:('C5',91), 8:('E5',95), 10:('G5',105), 12:('B5',97), 14:('D6',90)},
    {0:('C4',127), 2:('C4',127), 4:('G1',64), 6:('D2',64), 8:('D#3',64), 10:('A#3',64), 12:('F4',64), 14:('D4',64)},
    {0:('E-1',112), 4:('E-1',96), 8:('E-1',110), 12:('E-1',100)},
    {4:('F-1',97), 12:('F-1',103)},
    {2:('A-1',75), 6:('A-1',82), 10:('A-1',72), 14:('A-1',84)},
    {3:('C0',82), 11:('C0',94)},
]


def screen(style, family):
    im = Image.new('RGB', (1280, 800), C['bg'])
    d = ImageDraw.Draw(im)
    # Recreate the host chrome as a design context, not a capture of the MPC.
    d.rectangle((0, 0, 1279, 106), fill=C['host'])
    d.line((0, 106, 1279, 106), fill=C['red'], width=2)
    d.line((347, 23, 347, 92), fill=C['host_line'], width=1)
    d.line((680, 23, 680, 92), fill=C['host_line'], width=1)
    text(d, (20, 27), 'TRACK', face('roboto', 13), '#777777')
    text(d, (20, 54), 'Plugin 002', face('roboto', 26), '#eeeeee')
    text(d, (370, 27), 'PLUGIN', face('roboto', 13), '#777777')
    text(d, (370, 54), 'TrackerBoy Grid', face('roboto', 26), '#eeeeee')
    text(d, (702, 27), 'PRESET', face('roboto', 13), '#777777')
    text(d, (702, 56), '—', face('roboto', 23), '#777777')
    # Simple neutral host icons, drawn as shapes so no fallback glyph appears.
    d.polygon([(1080,47),(1091,47),(1095,52),(1112,52),(1105,73),(1076,73)], fill='#dddddd')
    d.rounded_rectangle((1182,45,1209,74), radius=2, outline='#dddddd', width=2)
    d.rectangle((1187,47,1202,56), fill='#dddddd')
    d.rectangle((1188,63,1203,72), outline='#dddddd', width=1)

    # Sixteen rows across eight tracks, using the existing Grid palette.
    d.rectangle((0, 108, 1279, 735), fill=C['bg'])
    text(d, (20, 113), 'ROW', face('roboto', 12, True), 'dim')
    gx, gy, gw, rh = 70, 143, 1200, 25
    tw = gw // 8
    for track in range(8):
        x = gx + track * tw
        d.rectangle((x, 114, x + tw - 4, 137), fill=C['selected'] if track == 2 else C['heading'])
        text(d, (x + 10, 116), f'{track+1:02d}', face('roboto', 16, True), 'ink')
        text(d, (x + tw - 14, 117), '16', face('roboto', 14), 'dim', 'ra')
        d.rectangle((x + tw - 3, 114, x + tw - 1, 543), fill=C['gutter'])
    for row in range(16):
        y = gy + row * rh
        if row % 4 == 0:
            d.rectangle((15, y, 62, y + rh - 2), fill=C['beat'])
        text(d, (53, y + 2), f'{row+1:02d}', face('roboto', 15), 'ink' if row % 4 == 0 else 'dim', 'ra')
        for track in range(8):
            x = gx + track * tw
            selected = track == 2 and row == 4
            bg = C['selected'] if selected else C['beat'] if row % 4 == 0 else C['cell']
            d.rectangle((x, y, x + tw - 5, y + rh - 2), fill=bg)
            if selected:
                d.rectangle((x, y, x + tw - 5, y + rh - 2), outline=C['accent'], width=1)
            n, vel = NOTES[track].get(row, ('---', None))
            text(d, (x+11, y+1), n, face('roboto', 18), 'ink' if vel else 'dim')
            text(d, (x+78, y+2), f'{vel:03d}' if vel else '...', face('roboto', 16), 'dim')

    # Track/routing status and the four current Q-Link values.
    text(d, (20, 558), 'TRACK 03', face(family, 16, True), 'accent')
    text(d, (112, 558), 'ELEKTRON DIGITONE II  /  CH 11', face(family, 16), 'dim')
    value_fields = [('NOTE', 'F#3'), ('VEL', '096'), ('GATE', '80%'), ('TIMING', '-12%')]
    for i, (label, value) in enumerate(value_fields):
        x = 565 + i * 174
        text(d, (x, 553), label, face(family, 13, True), 'dim')
        text(d, (x, 574), value, face(family, 20, True), 'ink')

    text(d, (20, 617), 'EDIT', face(family, 12, True), 'dim')
    text(d, (618, 617), 'ENTRY', face(family, 12, True), 'dim')
    text(d, (805, 617), 'BY', face(family, 12, True), 'dim')
    text(d, (941, 617), 'ROWS', face(family, 12, True), 'dim')
    text(d, (1098, 617), 'PATTERN', face(family, 12, True), 'dim')
    y, h = 641, 46
    for box, label in [((20,y,100,h),'COPY'), ((128,y,100,h),'PASTE'),
                       ((240,y,76,h),'UNDO'), ((324,y,76,h),'REDO'),
                       ((412,y,146,h),'CLEAR TRACK')]:
        button(d, box, label, style, family, font_size=16)
    button(d, (618,y,79,h), 'HOLD', style, family, font_size=15)
    button(d, (697,y,106,h), 'ADVANCE', style, family, selected=True, font_size=15)
    button(d, (812,y,91,h), '02', style, family, font_size=18)
    button(d, (930,y,126,h), '01–16', style, family, font_size=17)
    button(d, (1080,y,180,h), '01 / 08', style, family, font_size=18)

    # MPC's own page tabs, limited here to the two existing Q-Link banks.
    d.rectangle((0, 736, 1279, 799), fill='#101010')
    d.rectangle((15, 736, 195, 740), fill=C['red'])
    d.rectangle((228, 736, 409, 740), fill='#333333')
    text(d, (105, 762), 'BANK A', face('roboto', 19), '#f4f4f4', 'ma')
    text(d, (318, 762), 'BANK B', face('roboto', 19), '#f4f4f4', 'ma')
    return im


def popup(im, which, family, style):
    d = ImageDraw.Draw(im)
    x, y, w, h = (420, 155, 430, 460) if which == 'step' else (365, 145, 490, 505)
    d.rounded_rectangle((x, y, x+w, y+h), radius=4, fill=C['popup'], outline=C['accent'], width=2)
    d.rectangle((x+1, y+1, x+w-1, y+50), fill=C['selected'])
    text(d, (x+19, y+10), 'STEP  /  T03  ROW 05' if which == 'step' else 'TRACK  /  03',
         face(family, 20, True), 'ink')
    button(d, (x+w-46, y+8, 34, 34), '×', style, family, font_size=22)
    def field(col, row, label, val, width=172):
        xx, yy = x+20+col*195, y+70+row*67
        text(d, (xx, yy), label, face(family, 13, True), 'dim')
        d.rounded_rectangle((xx, yy+19, xx+width, yy+52), radius=2, fill=C['panel'], outline=C['line'])
        text(d, (xx+10, yy+22), val, face(family, 18, True), 'ink')
    if which == 'step':
        field(0,0,'NOTE', 'F#3'); field(1,0,'VELOCITY', '096')
        field(0,1,'GATE', '80%'); field(1,1,'TIMING', '−12%')
        field(0,2,'ROLL LENGTH', '02 STEPS'); field(1,2,'ROLL RATE', '1/32')
        field(0,3,'ROLL START', 'STEP 096'); field(1,3,'ROLL END VEL', '120')
        text(d, (x+20, y+342), 'CYCLES', face(family, 13, True), 'dim')
        for i in range(4):
            button(d, (x+20+i*58, y+365, 50, 36), str(i+1), style, family, selected=i != 3, font_size=17)
        button(d, (x+268, y+365, 142, 36), 'NOTE OFF', style, family, font_size=15)
        button(d, (x+20, y+415, 116, 32), 'REST', style, family, font_size=14)
        button(d, (x+146, y+415, 128, 32), 'COPY STEP', style, family, font_size=14)
    else:
        field(0,0,'LENGTH', '16 STEPS'); field(1,0,'STEP RATE', '1/16')
        field(0,1,'MIDI DEVICE', 'DIGITONE II'); field(1,1,'CHANNEL', '11')
        field(0,2,'SCALE', 'RYTM'); field(1,2,'ROOT', '—')
        d.line((x+20,y+282,x+w-20,y+282), fill=C['line'], width=1)
        text(d, (x+20,y+294), 'EUCLIDEAN FILL', face(family, 15, True), 'accent')
        field(0,4,'HITS / STEPS', '05  /  16'); field(1,4,'ROTATE', '00')
        button(d, (x+20,y+405,114,34), 'NOTE E-1', style, family, font_size=14)
        button(d, (x+144,y+405,114,34), 'VEL 096', style, family, font_size=14)
        button(d, (x+w-158,y+455,138,36), 'GENERATE', style, family, selected=True, font_size=15)
        button(d, (x+20,y+455,110,36), 'MUTE', style, family, font_size=15)
    return im


for name, style, family in [('a', 'solid', 'titillium'), ('b', 'outline', 'roboto')]:
    screen(style, family).save(HERE / f'concept-{name}.png')
    popup(screen(style, family), 'step' if name == 'a' else 'track', family, style).save(
        HERE / f'concept-{name}-popup.png')

for is_popup in (False, True):
    sheet = Image.new('RGB', (2560, 852), '#101010')
    draw = ImageDraw.Draw(sheet)
    text(draw, (24, 11), 'A  /  FILLED SWITCHES  ·  TITILLIUM', face('titillium', 22, True), 'ink')
    text(draw, (1304, 11), 'B  /  OUTLINED SWITCHES  ·  ROBOTO', face('roboto', 20, True), 'ink')
    for x, style, family, kind in [(0, 'solid', 'titillium', 'step'), (1280, 'outline', 'roboto', 'track')]:
        art = screen(style, family)
        if is_popup:
            popup(art, kind, family, style)
        sheet.paste(art, (x, 52))
    name = 'popup-comparison.png' if is_popup else 'control-comparison.png'
    sheet.save(HERE / name)

print('Wrote two screen styles, popup studies and side-by-side comparisons to', HERE)

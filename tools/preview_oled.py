#!/usr/bin/env python3
"""Render docs/oled.png: the OLED status screen in a few states (needs Pillow).
Mirrors the layout in main/oled.c; writes docs/oled.png."""
import os
import re
from PIL import Image
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
src = open(os.path.join(ROOT, 'main', 'fonts.h')).read()
fonts = {}
for name in ('small', 'medium', 'big'):
    bits = [int(x, 16) for x in re.findall(r'0x([0-9a-f]{2})', re.search(r'font_%s_bits\[\] = \{(.*?)\};' % name, src, re.S).group(1))]
    gl = {}
    for ch, w, off in re.findall(r"\{'(\\\\|\\'|.)', (\d+), (\d+)\}", re.search(r'font_%s_glyphs\[\] = \{(.*?)\};' % name, src, re.S).group(1)):
        gl[ch.replace("\\\\", "\\").replace("\\'", "'")] = (int(w), int(off))
    h = int(re.search(r'font_%s = \{(\d+)' % name, src).group(1))
    fonts[name] = (h, gl, bits)
def tw(f, s): return sum(fonts[f][1].get(c, fonts[f][1].get('?', (0, 0)))[0] for c in s)
def text(img, f, x, y, s):
    h, gl, bits = fonts[f]; pages = (h + 7) // 8
    for c in s:
        w, off = gl.get(c, gl.get('?'))
        for cx in range(w):
            for cy in range(h):
                if bits[off + cx * pages + cy // 8] >> (cy % 8) & 1 and 0 <= x+cx < 128 and 0 <= y+cy < 64:
                    img.putpixel((x + cx, y + cy), 1)
        x += w
def screen(top, big, bottom, s, head=True):
    img = Image.new('1', (128, 64))
    text(img, 'small', 0, 0, top)
    if head: text(img, 'small', 128 - tw('small', 'H'), 0, 'H')
    f, y = ('big', 16) if tw('big', big) <= 128 else ('medium', 21)
    text(img, f, (128 - tw(f, big)) // 2, y, big)
    text(img, 'small', 0, 64 - fonts['small'][0], bottom)
    for i in range(9):
        bh = 2 + i; x = 128 - 45 + i * 5
        for xx in range(4):
            for yy in (range(64 - bh, 64) if i < s else [63]):
                img.putpixel((x + xx, yy), 1)
    return img
shots = [screen('192.168.1.20', '146.520', '', 5), screen('192.168.1.20', '446.000', 'CH 1 23', 9),
         screen('Wi-Fi: joining', 'DCS.COD', 'SET', 0, False), screen('192.168.100.200', 'WWWWWW', '', 2)]
out = Image.new('L', (4 * 136 * 3, 64 * 3 + 6), 80)
for i, im in enumerate(shots):
    out.paste(im.convert('L').resize((128 * 3, 64 * 3), Image.NEAREST), (i * 136 * 3 + 3, 3))
out.save(os.path.join(ROOT, 'docs', 'oled.png'))

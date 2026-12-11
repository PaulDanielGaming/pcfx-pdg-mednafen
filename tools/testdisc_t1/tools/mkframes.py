#!/usr/bin/env python3
"""mkframes.py: the RAINBOW frames of test disc T1, as build/frames.h.

COLOURS: the 16 test colours (8 greys, 8 colours), each as Y8 U4 V4 for the
TETSU palette and as Y U V (U, V = U4 * 16, V4 * 16) for RAINBOW, so the
two paths are given the same colour.
Frames (14 strips, 224 lines):
  bars    strips 7-9 the greys, 10-12 the colours (32 pixels a bar),
          strips 0-6 the same, strip 13 black.
  gap0/1  two pictures shown in turn for the end-gap test: strips in two
          greys, swapped between the two, strip 14 (the last) white.
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from rbenc import frame

GREYS = [(y, 8, 8) for y in (0x10, 0x30, 0x50, 0x70, 0x90, 0xB0, 0xD0, 0xF0)]
COLS = [(0x50, 0x6, 0xE),   # red
        (0x90, 0x4, 0x3),   # green
        (0x30, 0xE, 0x7),   # blue
        (0xC0, 0x2, 0x9),   # yellow
        (0xA0, 0xA, 0x2),   # cyan
        (0x70, 0xC, 0xD),   # magenta
        (0xA0, 0x6, 0xA),   # skin
        (0xB0, 0xA, 0x6)]   # sky
ALL = GREYS + COLS

def yuv(c):
    return (c[0], c[1] * 16, c[2] * 16)

def row(cs):
    out = []
    for c in cs:
        out += [yuv(c)] * 2
    return out

bars = [row(GREYS)] * 10
bars = [row(GREYS)] * 3 + [row(COLS)] * 4 + [row(GREYS)] * 3 + [row(COLS)] * 3 + [[(0x10, 0x80, 0x80)] * 16]
assert len(bars) == 14

def gap(phase):
    rows = []
    for s in range(13):
        a, b = ((0x50, 0x80, 0x80), (0x90, 0x80, 0x80))
        if (s + phase) & 1:
            a, b = b, a
        rows.append([a if ((x + s + phase) & 1) else b for x in range(16)])
    rows.append([(0xF0, 0x80, 0x80)] * 16)
    return rows

F = {'bars': frame(bars), 'gap0': frame(gap(0)), 'gap1': frame(gap(1))}

with open(sys.argv[1], 'w') as o:
    o.write('/* made by tools/mkframes.py */\n')
    o.write('static const u16 g_colours[16] = { %s };\n' % ', '.join('0x%02X%X%X' % c for c in ALL))
    for k, v in F.items():
        assert len(v) % 2 == 0
        words = [v[i] | v[i + 1] << 8 for i in range(0, len(v), 2)]   # RAINBOW reads the low byte of a KRAM word first
        o.write('static const u16 g_%s[%d] = {\n' % (k, len(words)))
        for i in range(0, len(words), 12):
            o.write('  ' + ', '.join('0x%04X' % w for w in words[i:i + 12]) + ',\n')
        o.write('};\n')
    for k, v in F.items():
        print(k, len(v), 'bytes')

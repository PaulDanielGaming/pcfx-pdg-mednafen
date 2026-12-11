#!/usr/bin/env python3
"""rbenc.py: a RAINBOW strip encoder for flat 16x16 macroblocks (DC only).

The Huffman codes are inverted from Mednafen's RAINBOW decoder tables
(mednafen/src/pcfx/rainbow_*.inc, from David Michel's tables).  Each
macroblock is one flat colour: four Y blocks, one U and one V block, each a
DC difference followed by the end-of-block code.  The first strip of a frame
is type 0xFF and carries the quantisation tables (all 2: a DC value d gives
a pixel of 128 + d in Mednafen); the rest are type 0xF8.  Each strip ends
with 4 zero bytes inside its size, so the decoder's look-ahead (up to 12
bits) stays inside the strip, and is padded to an even size, so every strip
header sits on an even KRAM byte.
"""
import os, re, sys

# the repository's Mednafen source (tools/testdisc_t1/tools -> mednafen/src/pcfx)
MED = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', 'mednafen', 'src', 'pcfx') + os.sep

def load(name):
    t = open(MED + name).read()
    return [(int(a, 16), int(b, 16)) for a, b in re.findall(r'\{\s*(0x[0-9A-Fa-f]+)\s*,\s*(0x[0-9A-Fa-f]+)\s*\}', t)]

def invert(table, peek):
    codes = {}
    for idx, (val, bitc) in enumerate(table):
        if bitc == 0:
            continue
        code = idx >> (peek - bitc)
        if val not in codes or codes[val][1] > bitc:
            codes[val] = (code, bitc)
    return codes

DCY = invert(load('rainbow_dcy.inc'), 9)
DCUV = invert(load('rainbow_dcuv.inc'), 8)
ACY = invert(load('rainbow_acy.inc'), 12)
ACUV = invert(load('rainbow_acuv.inc'), 12)

class Bits:
    def __init__(self):
        self.v = 0
        self.n = 0
        self.out = bytearray()
    def put(self, code, n):
        for i in range(n - 1, -1, -1):
            self.v = (self.v << 1) | ((code >> i) & 1)
            self.n += 1
            if self.n == 8:
                self.out.append(self.v)
                if self.v == 0xFF:
                    self.out.append(0x00)       # the decoder skips the byte after 0xFF
                self.v = 0
                self.n = 0
    def flush(self):
        while self.n:
            self.put(0, 1)
        return bytes(self.out)

def cat(d):
    d = abs(d)
    n = 0
    while d:
        n += 1
        d >>= 1
    return n

def put_dc(b, table, d):
    n = cat(d)
    code, bc = table[n]
    b.put(code, bc)
    if n:
        b.put(d if d > 0 else d + (1 << n) - 1, n)

def put_eob(b, table):
    code, bc = table[0x00]
    b.put(code, bc)

def strip(cols, first, fault=None, arg=0):
    """cols: 16 (y, u, v) values 0-255; returns the strip's bytes.

    fault, for the strip-fault tests:
      'odd'      one extra zero byte, not padded: the strip's size is odd,
                 so the next strip's header starts on an odd byte
      'garbage'  after the first 40 bytes of coded data, bytes that do not
                 decode as the picture (no 0xFF), size unchanged
      'short'    the coded data cut to a third and the size with it, so the
                 decoder runs out of data inside the strip
      'nohdr'    the header's 0xFF written as 0x00
      'size'     zero bytes added inside the strip to a total of arg bytes
    """
    b = Bits()
    dy = du = dv = 0
    for (y, u, v) in cols:
        ty, tu, tv = y - 128, u - 128, v - 128
        for k in range(4):
            put_dc(b, DCY, ty - dy)
            dy = ty
            put_eob(b, ACY)
        put_dc(b, DCUV, tu - du)
        du = tu
        put_eob(b, ACUV)
        put_dc(b, DCUV, tv - dv)
        dv = tv
        put_eob(b, ACUV)
    payload = b.flush()
    if fault == 'garbage':
        n = len(payload) - 40
        payload = payload[:40] + bytes((0x35 + 0x5B * k) & 0x7F for k in range(n))
    if fault == 'short':
        payload = payload[:len(payload) // 3]
    if first:
        payload = bytes([2] * 128) + payload
    payload += b'\x00' * 4
    if fault == 'odd':
        if not (len(payload) & 1):
            payload += b'\x00'
    elif len(payload) & 1:
        payload += b'\x00'
    if fault == 'size':
        payload += b'\x00' * (arg - 4 - len(payload))
    size = len(payload) + 2
    head = bytes([0x00 if fault == 'nohdr' else 0xFF, 0xFF if first else 0xF8, size >> 8, size & 0xFF])
    return head + payload

def frame(rows, faults=None):
    """rows: one list of 16 (y, u, v) per strip; faults: {strip: (fault, arg)}."""
    faults = faults or {}
    return b''.join(strip(r, i == 0, *faults.get(i, (None, 0))) for i, r in enumerate(rows))

if __name__ == '__main__':
    print('DC Y codes', sorted(DCY.items())[:16])
    print('DC UV codes', sorted(DCUV.items())[:12])
    print('EOB Y', ACY[0], 'EOB UV', ACUV[0])
    f = frame([[(128, 128, 128)] * 16] * 14)
    print('flat grey frame', len(f), 'bytes')

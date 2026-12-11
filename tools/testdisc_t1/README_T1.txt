PC-FX PDG MEDNAFEN TEST DISC T1
2026-12-10. Built from tools/testdisc_t1 in the pcfx-pdg-mednafen repository.

DISC
  t1_cd.bin and t1_cd.cue: one data track, MODE1/2048, 300 sectors (the cue
  layout of the GhostWing FX test discs that ran on the console). Burn the cue
  to CD-R. The program is 16 KB and loads once at boot; the disc is not read
  again, so either console will do.

RUN
  No pad needed. The pages run in a cycle of about 70 s and repeat until the
  console is switched off. Capture at least three cycles (4 minutes) at 60
  frames a second, the same way as the earlier captures.

PAGES

  1  VRAM READ (12 s)
     What it tests  What the HuC6270 returns when VRR is read soon after MARR is
                    set: the Zenki FX patch r7 fault (EARLY VRAM READ check).
     Method         HuC6270-A. VRAM 0x2000 read first, so the VDC has fetched
                    0x2001 (A5A6). Then MARR set to 0x1000+d, VRR selected and
                    read after d NOPs, d = 0 to 48. Word 0x1000+d holds B000+d.
                    Column A: in vertical blanking, VDC background off.
                    Column B: on raster line 118 (active display), VDC
                    background on.
     On screen      Per row: NOPs, then for A and B the word read, its kind
                    (NEW: the word asked for; OLD: A5A6; OLD0: A5A5; ????:
                    anything else) and how many of 5 runs read NEW. Green rows:
                    5 of 5 NEW in both columns; red rows otherwise. C and the
                    cycle number at the top right.
     Mednafen       Every row NEW, 5 of 5 (Mednafen holds the CPU until the word
                    is ready). Its EARLY VRAM READ check logs the short delays
                    as 1 to 14 CPU clocks early.

  2  COLOUR (12 s)
     What it tests  Whether the console shows a colour from the palette (KING)
                    and the same colour from a RAINBOW movie frame alike, and
                    what the capture chain does to known colours.
     Method         16 colours, the same Y, U and V both ways:
                      greys   Y 10 30 50 70 90 B0 D0 F0, U V 80
                      colours red 50/60/E0, green 90/40/30, blue 30/E0/70,
                              yellow C0/20/90, cyan A0/A0/20, magenta 70/C0/D0,
                              skin A0/60/A0, sky B0/A0/60 (Y/U/V, hexadecimal)
                    Top half: KING BG1 from the TETSU palette. Bottom half:
                    one RAINBOW frame, flat 16x16 blocks. Bars 32 pixels wide.
     Mednafen       Top and bottom identical, to the level.

  3  END GAP (8 x 5 s)
     What it tests  The smallest number of zero bytes the console needs after
                    a movie frame's last strip (NO END GAP check; GhostWing FX
                    r33 to r35 had none and lost the bottom strip).
     Method         Two RAINBOW frames shown in turn, 30 a second, 14 strips,
                    the last strip white. In video memory each frame is
                    followed by N zero bytes and then the next frame's first
                    strip, as in a film packed slot to slot. N = 0, 2, 4, 6, 8,
                    10, 12, 16, shown at the top. Every strip ends with 4 zero
                    bytes inside its own size. The backdrop is magenta.
     On screen      A strip the console does not show reads as black or
                    magenta (the backdrop) in place of the white strip.
     Mednafen       Report mode: every N shows the white strip; NO END GAP is
                    logged for N = 0 only. Strict mode: for N = 0 the white
                    strip is left out and the magenta backdrop shows there.

  4  BACKDROP (6 s)
     What it tests  The colour the console shows where no layer is drawn.
     Method         Every layer off but the text line; TETSU palette entry 0
                    set to magenta.
     Mednafen       Magenta.

AFTER THE CAPTURE
  Each page's results set the matching hardware check:
    1  how many NOPs the console needs, and what an early read returns
       (pcfx.vdc_read_pace and the EARLY VRAM READ check)
    2  whether movie colour and palette colour differ on the console, and
       the capture chain's levels for the colour calibration
    3  the smallest end gap the console accepts (NO END GAP)
    4  the backdrop colour shown in a strip the console leaves out

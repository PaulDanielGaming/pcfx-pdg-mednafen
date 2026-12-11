PC-FX PDG MEDNAFEN TEST DISC T1
2026-12-11. Built from tools/testdisc_t1 in the pcfx-pdg-mednafen repository.

DISC
  t1_cd.bin and t1_cd.cue: one data track, MODE1/2048, 300 sectors (the cue
  layout of the GhostWing FX test discs that ran on the console). Burn the cue
  to CD-R. The program loads once at boot; the disc is not read again, so
  either console will do.

RUN
  No pad needed. Every test runs three times (three cycles of about 2.5
  minutes), then the screen reads "T1 COMPLETE: 3 CYCLES RUN" and "TURN OFF
  THE CONSOLE." Capture from power-on to that screen, about 8 minutes, at 60
  frames a second, the same way as the earlier captures.

PAGES (each cycle, in this order)

  0  TITLE (3 s)  The cycle number.

  1  VRAM READ (12 s)
     Tests          What the HuC6270 returns when VRR is read soon after MARR is
                    set: the Zenki FX patch r7 fault (EARLY VRAM READ check).
     Method         HuC6270-A. VRAM 0x2000 read first, so the VDC has fetched
                    0x2001 (A5A6). Then MARR set to 0x1000+d, VRR selected and
                    read after d NOPs, d = 0 to 48. Word 0x1000+d holds B000+d.
                    Column A: in vertical blanking, VDC background off.
                    Column B: on raster line 118 (active display), VDC
                    background on. Five runs.
     On screen      Per row: NOPs, then for A and B the word read, its kind
                    (NEW: the word asked for; OLD: A5A6; OLD0: A5A5; ????:
                    anything else) and how many of 5 runs read NEW. Green rows:
                    5 of 5 NEW in both columns; red rows otherwise.
     Mednafen       Every row NEW, 5 of 5. Its EARLY VRAM READ check logs the
                    short delays as 1 to 14 CPU clocks early.

  2  COLOUR BARS (12 s)
     Tests          Whether the console shows a colour from the palette (KING)
                    and the same colour from a RAINBOW movie frame alike.
     Method         16 colours, the same Y, U and V both ways:
                      greys   Y 10 30 50 70 90 B0 D0 F0, U V 80
                      colours red 50/60/E0, green 90/40/30, blue 30/E0/70,
                              yellow C0/20/90, cyan A0/A0/20, magenta 70/C0/D0,
                              skin A0/60/A0, sky B0/A0/60 (Y/U/V, hexadecimal)
                    Top half: KING BG1 from the TETSU palette. Bottom half: one
                    RAINBOW frame, flat 16x16 blocks. Bars 32 pixels wide.
     Mednafen       Top and bottom identical, to the level.

  3  END GAP (8 x 4 s)
     Tests          The smallest number of zero bytes the console needs after a
                    movie frame's last strip (NO END GAP check; GhostWing FX r33
                    to r35 had none and lost the bottom strip).
     Method         Two RAINBOW frames shown in turn, 30 a second, 14 strips,
                    the last strip white. In video memory each frame is
                    followed by N zero bytes and then the next frame's first
                    strip, as in a film packed slot to slot. N = 0, 2, 4, 6, 8,
                    10, 12, 16, shown at the top. Every strip ends with 4 zero
                    bytes inside its own size. Backdrop magenta.
     On screen      A strip the console does not show reads as black or
                    magenta in place of the white strip.
     Mednafen       Report mode: every N shows the white strip; NO END GAP is
                    logged for N = 0 only. Strict mode: for N = 0 the white
                    strip is left out and the magenta backdrop shows there.

  4  STRIP FAULTS (8 x 4 s)
     Tests          What the console draws for a movie strip that is wrong, the
                    cases behind the Queen of Queens confetti and the Far East
                    of Eden black bars.
     Method         The END GAP frames, 16 zero bytes after each, with strip 8
                    (lines 118-133) altered:
                      ODD        strip 8 one byte longer, so strips 9-14 start
                                 on odd bytes (Far East of Eden r5)
                      BAD DATA   strip 8's coded data replaced after 40 bytes,
                                 size unchanged (the confetti case)
                      SHORT      strip 8 cut to a third, size with it
                      NO HEADER  strip 8's 0xFF header byte written as 0x00
                      SIZE 1000, 2000, 3000, 6000   strip 8 made that many
                                 bytes long with zero bytes inside it
     On screen      The two pictures in turn; the name of the fault at the top.
     Mednafen       See T1_in_Mednafen.txt.

  5  STRIP LIMIT (8 x 4 s)
     Tests          How far down the screen RAINBOW strips are shown
                    (GhostWing FX lost its 15th strip from line 6).
     Method         15 strips from lines 0, 2, 4 and 6; 14 strips from lines
                    8, 12, 16 and 20. The last strip white. RAINBOW decodes one
                    strip per 16 lines from the first line and shows each 16
                    lines after decoding it; the line decoding ends on is
                    shown at the top.
     Mednafen       See T1_in_Mednafen.txt.

  6  BACKDROP (6 s)
     Tests          The colour the console shows where no layer is drawn.
     Method         Every layer off but the text; TETSU palette entry 0
                    magenta.
     Mednafen       Magenta.

  7  COLOUR GRID (4 x 6 s)
     Tests          The colour of every palette chroma value on the console,
                    for the colour calibration, from the palette and from
                    RAINBOW.
     Method         16x16 pixel cells. Grid A: a grey ramp, Y 00, 11 ... FF,
                    then V 0-7 a row, U 0-F across, Y 80. Grid B: V 8-F. Each
                    grid shown from the palette (KING BG1), then as a RAINBOW
                    frame with the same values.
     Mednafen       The palette and RAINBOW versions identical.

  8  VRAM WRITES (10 s)
     Tests          Whether the HuC6270 keeps every word written as fast as
                    the CPU can write.
     Method         HuC6270-A. MAWR set, then 64 words written with 0, 1, 2, 4
                    or 8 NOPs between writes, then read back slowly. Five runs,
                    in vertical blanking with the background off (A) and on
                    raster line 118 with it on (B).
     On screen      Words wrong of 320 for each spacing and column. Green rows:
                    none wrong.
     Mednafen       See T1_in_Mednafen.txt.

  9  PALETTE WRITE MID-PICTURE (6 s)
     Tests          When the console applies a palette change made during the
                    picture.
     Method         The screen from line 40 down in palette entry 17. Each
                    field: entry 17 set blue in vertical blanking, green at
                    raster line 100 and red at raster line 160.
     On screen      Blue, green and red bands if each change shows at once;
                    the band edges give the lines where the changes take
                    effect.
     Mednafen       See T1_in_Mednafen.txt.

  END   "T1 COMPLETE: 3 CYCLES RUN" and "TURN OFF THE CONSOLE."

AFTER THE CAPTURE
  Each page sets the matching part of PC-FX PDG Mednafen:
    1, 8  VRAM read and write timing (pcfx.vdc_read_pace, the EARLY VRAM READ
          check)
    2, 7  the colour calibration (pcfx.chroma_gain, pcfx.gamma) and whether
          palette and movie colour differ
    3     the smallest end gap (NO END GAP)
    4     what each strip fault shows (STRIP MISALIGNED, STRIP CORRUPT, STRIP
          MISSING, LARGE STRIP)
    5     the last line RAINBOW strips reach
    6     the backdrop colour shown in a strip the console leaves out
    9     when palette writes take effect

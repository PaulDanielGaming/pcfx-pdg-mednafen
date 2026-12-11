/* Test disc T1 for the PC-FX PDG Mednafen hardware checks.

   Runs by itself (no pad needed) and repeats until the console is switched
   off; every result is on screen, so a 60 frames a second capture of a few
   cycles is the whole record.  The pages, about 70 s a cycle:

   1  VRAM READ (12 s)  HuC6270-A: MARR set to a word, VRR selected, then
      read after 0 to 48 NOPs.  Done twice: in vertical blanking with the
      VDC background off, and on raster line 118 (active display) with the
      background on, when the VDC also fetches for the screen.  Each line
      shows the value read; NEW is the word asked for, OLD the word the VDC
      had fetched before (MARR's previous address plus one), anything else
      as read.  Five runs a cycle; the page shows the last and counts how
      many of the five gave NEW.
   2  COLOUR (12 s)  The same 16 colours (8 greys, 8 colours) drawn twice:
      the top half from the TETSU palette through KING BG1, the bottom half
      as a RAINBOW frame with the same Y, U and V.  Bars 32 pixels wide.
   3  END GAP (8 x 5 s)  Two RAINBOW frames shown in turn, 30 a second,
      14 strips, the last strip white.  In KRAM each frame is followed by
      N zero bytes and then the next frame's first strip, as in a film
      packed slot to slot.  N = 0, 2, 4, 6, 8, 10, 12, 16, shown at the
      top.  The backdrop (TETSU palette entry 0) is magenta here, so a
      strip the console does not show reads as black or magenta.
   4  BACKDROP (6 s)  Every layer off but the text: the screen shows the
      backdrop, palette entry 0, set to magenta.

   KRAM: bank A (words 0x00000-0x1FFFF) holds the RAINBOW frames, bank B
   the KING planes (BG1 at 0x20000, the text, BG0, at 0x30000), as the
   GhostWing FX player that ran on the console (diag D2) lays them out. */

#include <pcfx/types.h>
#include <pcfx/v810.h>
#include <pcfx/king.h>
#include <pcfx/tetsu.h>
#include <pcfx/vdc.h>
#include <pcfx/romfont.h>

#include "frames.h"

#define TEXT_CG_WORD   0x30000          /* BG0: 16 colours, 256 x 240 */
#define TEXT_ROW_WORDS 64
#define BARS_CG_WORD   0x20000          /* BG1: 256 colours, 256 x 112 */
#define BARS_ROW_WORDS 128
#define BARS_LINES     112

#define PAL_BARS  0x000                 /* BG1: entries 1-16 the bars */
#define PAL_TEXT  0x1E0                 /* BG0 */
#define COL_CLEAR 0
#define COL_TEXT  1
#define COL_BACK  2
#define COL_GOOD  3
#define COL_BAD   4

#define FR_BARS   0x00000               /* RAINBOW frames, KRAM words */
#define FR_GAP    0x02000

#define START_LINE 6
#define STRIPS     14

static volatile u32 g_fields;
static volatile u16 * const VDCA_SR = (u16 *)0x80000400;

__attribute__((interrupt_handler)) void vblank_irq(void)
{
    if (*VDCA_SR & 0x20)
        g_fields++;
}

static inline void king_reg16(u16 reg, u16 v) { out16(0x600, reg); out16(0x604, v); }
static inline void king_reg32(u16 reg, u32 v) { out16(0x600, reg); out32(0x604, v); }
static inline void tetsu_reg16(u16 reg, u16 v) { out16(0x300, reg); out16(0x304, v); }
static inline void vdc_reg(u16 reg, u16 v) { out16(0x400, reg); out16(0x404, v); }

static u16 s_vdc_cr = VDC_CR_IRQ_VC;

static void wait_fields(u32 n)
{
    u32 t = g_fields + n;
    while ((s32)(g_fields - t) < 0)
        ;
}

static u16 raster(void)
{
    return (in16(0x300) >> 5) & 0x1FF;
}

/* ---- text: BG0, 16 colours, the BIOS 8x8 font ---- */

static void text_clear(void)
{
    int i;
    king_set_kram_write(TEXT_CG_WORD, 1);
    for (i = 0; i < 240 * TEXT_ROW_WORDS; i++)
        king_kram_write(0);
}

static u16 s_fg = COL_TEXT;

static void put_char(int cx, int y, char c)
{
    const u8 *g = romfont_get((u8)c, ROMFONT_ANK_8x8);
    int row, x;
    for (row = 0; row < 8; row++) {
        u16 w0 = 0, w1 = 0;
        for (x = 0; x < 4; x++) {
            w0 |= (((g[row] >> (7 - x)) & 1) ? s_fg : COL_BACK) << (12 - 4 * x);
            w1 |= (((g[row] >> (3 - x)) & 1) ? s_fg : COL_BACK) << (12 - 4 * x);
        }
        king_set_kram_write(TEXT_CG_WORD + (y + row) * TEXT_ROW_WORDS + cx * 2, 1);
        king_kram_write(w0);
        king_kram_write(w1);
    }
}

static void put_str(int cx, int y, const char *s)
{
    while (*s)
        put_char(cx++, y, *s++);
}

static char *hex4(char *p, u16 v)
{
    static const char h[] = "0123456789ABCDEF";
    int i;
    for (i = 3; i >= 0; i--)
        *p++ = h[(v >> (i * 4)) & 15];
    return p;
}

static char *dec(char *p, u32 v, int w)
{
    char t[10];
    int n = 0;
    do { t[n++] = '0' + v % 10; v /= 10; } while (v);
    while (n < w) t[n++] = ' ';
    while (n) *p++ = t[--n];
    return p;
}

/* ---- page 1: VRAM read timing ---- */

#define VR_NEW   0x1000                 /* VRAM words 0x1000+d hold 0xB000+d */
#define VR_OLD   0x2000                 /* 0x2000 holds 0xA5A5, 0x2001 0xA5A6 */
#define NDELAY 12
static const u8 s_delays[NDELAY] = { 0, 1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48 };
static u16 s_val[2][NDELAY];            /* [condition][delay] last value read */
static u8  s_newcnt[2][NDELAY];         /* NEW in this cycle's runs */
#define RUNS 5

static void vram_fill(void)
{
    int i;
    vdc_reg(VDC_REG_MAWR, VR_NEW);
    out16(0x400, VDC_REG_DATA);
    for (i = 0; i < 64; i++)
        out16(0x404, 0xB000 + i);
    vdc_reg(VDC_REG_MAWR, VR_OLD);
    out16(0x400, VDC_REG_DATA);
    out16(0x404, 0xA5A5);
    out16(0x404, 0xA5A6);
    out16(0x404, 0xA5A7);
}

/* Read VR_OLD (let the VDC finish that read and fetch VR_OLD + 1), then
   set MARR to addr, select VRR and read after n NOPs.  In assembler so the
   NOPs are the only thing between the select and the read. */
#define TRIAL(n) \
    static u16 trial_##n(u16 addr) { \
        u16 v, t; int k; \
        vdc_reg(VDC_REG_MARR, VR_OLD); \
        out16(0x400, VDC_REG_DATA); \
        (void)in16(0x404); \
        for (k = 0; k < 64; k++) __asm__ volatile ("nop"); \
        __asm__ volatile ( \
            "movea 1, r0, %1\n\t" \
            "out.h %1, 0x400[r0]\n\t" \
            "out.h %2, 0x404[r0]\n\t" \
            "movea 2, r0, %1\n\t" \
            "out.h %1, 0x400[r0]\n\t" \
            ".rept " #n "\n\tnop\n\t.endr\n\t" \
            "in.h 0x404[r0], %0" \
            : "=r"(v), "=&r"(t) : "r"(addr) : "memory"); \
        return v; }

TRIAL(0) TRIAL(1) TRIAL(2) TRIAL(3) TRIAL(4) TRIAL(6) TRIAL(8) TRIAL(12)
TRIAL(16) TRIAL(24) TRIAL(32) TRIAL(48)

static u16 trial(int i, u16 addr)
{
    switch (i) {
    case 0: return trial_0(addr);   case 1: return trial_1(addr);
    case 2: return trial_2(addr);   case 3: return trial_3(addr);
    case 4: return trial_4(addr);   case 5: return trial_6(addr);
    case 6: return trial_8(addr);   case 7: return trial_12(addr);
    case 8: return trial_16(addr);  case 9: return trial_24(addr);
    case 10: return trial_32(addr); default: return trial_48(addr);
    }
}

static void vram_run(void)
{
    int c, i, r, on;
    for (c = 0; c < 2; c++)
        for (i = 0; i < NDELAY; i++)
            s_newcnt[c][i] = 0;
    for (r = 0; r < RUNS; r++)
        for (c = 0; c < 2; c++) {
            vdc_reg(VDC_REG_CR, c ? (VDC_CR_IRQ_VC | VDC_CR_BB) : VDC_CR_IRQ_VC);
            for (i = 0; i < NDELAY; i++) {
                u16 a = VR_NEW + s_delays[i], v;
                if (c) {
                    while (raster() != 118) ;   /* raster line 118: active display */
                } else {
                    u32 f = g_fields;
                    while (g_fields == f) ;     /* just after vblank starts */
                }
                on = irq_disable();
                v = trial(i, a);
                irq_restore(on);
                s_val[c][i] = v;
                if (v == 0xB000 + s_delays[i])
                    s_newcnt[c][i]++;
            }
        }
    vdc_reg(VDC_REG_CR, s_vdc_cr);
}

/* 31 columns at most: the text plane is 256 pixels wide. */
static void vram_page(void)
{
    char l[40], *p;
    int i, c;
    put_str(1, 10, "T1  VRAM READ AFTER MARR");
    put_str(1, 20, "HUC6270-A, VRR READ AFTER NOPS");
    put_str(1, 34, "     A: VBLANK   B: LINE 118");
    put_str(1, 44, "NOP  WORD KIND N  WORD KIND N");
    for (i = 0; i < NDELAY; i++) {
        p = dec(l, s_delays[i], 3);
        for (c = 0; c < 2; c++) {
            u16 v = s_val[c][i];
            const char *k = v == 0xB000 + s_delays[i] ? "NEW " :
                            v == 0xA5A6 ? "OLD " : v == 0xA5A5 ? "OLD0" : "????";
            *p++ = ' '; *p++ = ' ';
            p = hex4(p, v);
            *p++ = ' ';
            while (*k) *p++ = *k++;
            *p++ = ' ';
            p = dec(p, s_newcnt[c][i], 1);
        }
        *p = 0;
        s_fg = (s_newcnt[0][i] == RUNS && s_newcnt[1][i] == RUNS) ? COL_GOOD : COL_BAD;
        put_str(1, 56 + i * 10, l);
        s_fg = COL_TEXT;
    }
    put_str(1, 178, "A: VDC BG OFF, IN VBLANK");
    put_str(1, 188, "B: VDC BG ON, RASTER LINE 118");
    put_str(1, 198, "NEW: WORD ASKED FOR (B0XX)");
    put_str(1, 208, "OLD: PREVIOUS WORD+1 (A5A6)");
    put_str(1, 218, "N: RUNS OF 5 THAT READ NEW");
}

/* ---- RAINBOW ---- */

static void kram_load(u32 word, const u16 *src, u32 n)
{
    u32 i;
    king_set_kram_write(word, 1);
    for (i = 0; i < n; i++)
        king_kram_write(src[i]);
}

static void kram_zero(u32 word, u32 n)
{
    u32 i;
    king_set_kram_write(word, 1);
    for (i = 0; i < n; i++)
        king_kram_write(0);
}

static u32 s_rb_frame;                  /* KRAM word of the frame shown */
static int s_rb_on;

/* Called once a field, after vblank, as the GhostWing FX player does it. */
static void rainbow_field(void)
{
    if (!s_rb_on) {
        king_reg16(0x40, 0);
        return;
    }
    king_reg32(0x41, s_rb_frame);
    king_reg16(0x43, STRIPS);
    king_reg16(0x42, START_LINE);
    king_reg16(0x40, 1);
}

static void wait_shown(u32 n)
{
    u32 t = g_fields + n, f = g_fields;
    while ((s32)(g_fields - t) < 0) {
        if (g_fields != f) {
            f = g_fields;
            rainbow_field();
        }
    }
}

/* ---- layers ---- */

static void layers(int text, int bars, int rb)
{
    tetsu_set_video_mode(TETSU_LINES_262, 0, TETSU_DOTCLOCK_5MHz,
                         TETSU_COLORS_16, TETSU_COLORS_16, 0, 0,
                         text, bars, 0, 0, rb);
}

/* Lines 0-47 the greys, 48-111 the colours (as the RAINBOW frame's
   strips 0-6), lines 112-255 colour 0, transparent: RAINBOW shows. */
static void bars_draw(void)
{
    int y, x;
    king_set_kram_write(BARS_CG_WORD, 1);
    for (y = 0; y < 256; y++) {
        int base = y < 48 ? 1 : 9;
        for (x = 0; x < BARS_ROW_WORDS; x++) {
            u16 c = y < BARS_LINES ? base + (x * 2) / 32 : 0;
            king_kram_write(c | (c << 8));
        }
    }
}

static void video_init(void)
{
    u16 mp[16];
    int i;

    king_init();
    tetsu_init();
    vdc_init_5MHz(0);
    king_set_kram_pages(0, 0, 0, 0);

    king_set_bg_mode(KING_BGMODE_16_PAL, KING_BGMODE_256_PAL, KING_BGMODE_NONE, KING_BGMODE_NONE);
    king_set_bg_prio(KING_BGPRIO_3, KING_BGPRIO_2, KING_BGPRIO_HIDE, KING_BGPRIO_HIDE, 0);
    king_set_bg_size(KING_BG0, KING_BGSIZE_256, KING_BGSIZE_256, KING_BGSIZE_256, KING_BGSIZE_256);
    king_set_bg_size(KING_BG1, KING_BGSIZE_256, KING_BGSIZE_256, KING_BGSIZE_256, KING_BGSIZE_256);
    king_set_bat_cg_addr(KING_BG0, 0, TEXT_CG_WORD / 1024);
    king_set_bat_cg_addr(KING_BG0SUB, 0, TEXT_CG_WORD / 1024);
    king_set_bat_cg_addr(KING_BG1, 0, BARS_CG_WORD / 1024);
    king_set_scroll(KING_BG0, 0, 0);
    king_set_scroll(KING_BG1, 0, 0);

    /* Bank B: BG0 two CG fetches, BG1 four, as the D2 player. */
    for (i = 0; i < 16; i++)
        mp[i] = KING_CODE_NOP;
    mp[8] = KING_CODE_BG0_CG_0;
    mp[9] = KING_CODE_BG0_CG_1;
    mp[10] = KING_CODE_BG1_CG_0;
    mp[11] = KING_CODE_BG1_CG_1;
    mp[12] = KING_CODE_BG1_CG_2;
    mp[13] = KING_CODE_BG1_CG_3;
    king_disable_microprogram();
    king_write_microprogram(mp, 0, 16);
    king_enable_microprogram();

    tetsu_reg16(5, (PAL_TEXT / 2) | ((PAL_BARS / 2) << 8));
    tetsu_set_rainbow_palette(0);
    tetsu_set_palette(PAL_TEXT + COL_TEXT, 0xEE88);    /* white */
    tetsu_set_palette(PAL_TEXT + COL_BACK, 0x1088);    /* near black */
    tetsu_set_palette(PAL_TEXT + COL_GOOD, 0x9043);    /* green */
    tetsu_set_palette(PAL_TEXT + COL_BAD, 0x506E);     /* red */
    for (i = 0; i < 16; i++)
        tetsu_set_palette(PAL_BARS + 1 + i, g_colours[i]);
    tetsu_set_palette(0, 0x0088);                      /* backdrop black */

    /* back to front: RAINBOW, BG1 (bars), BG0 (text) */
    tetsu_set_priorities(0, 0, 3, 2, 0, 0, 1);

    text_clear();
    bars_draw();
    out16(0x204, 1);                    /* RAINBOW decode on */

    /* VDC-A: vblank interrupt; VRAM 0-0x7FF (BAT) left 0, so its
       background is transparent; it is not shown (TETSU) in any case. */
    irq_set_mask(0x7F);
    irq_set_raw_handler(0xC, vblank_irq);
    vdc_reg(VDC_REG_CR, s_vdc_cr);
    irq_set_mask(0x77);
    irq_set_level(8);
    irq_enable();
}

static const u8 s_gaps[] = { 0, 2, 4, 6, 8, 10, 12, 16 };

/* Frame 0, N zero bytes, frame 1, N zero bytes, frame 0 again (what follows
   frame 1), N zero bytes; returns the two frames' KRAM words. */
static void gap_load(int n, u32 *f0, u32 *f1)
{
    u32 w = FR_GAP, z = n / 2, len = sizeof(g_gap0) / 2;
    kram_zero(FR_GAP, 3 * (len + z) + 64);
    *f0 = w;
    kram_load(w, g_gap0, len); w += len + z;
    *f1 = w;
    kram_load(w, g_gap1, len); w += len + z;
    kram_load(w, g_gap0, len);
}

int main(int argc, char *argv[])
{
    char l[40], *p;
    int i;
    u32 cycle = 0;

    video_init();
    vram_fill();
    kram_zero(FR_BARS, sizeof(g_bars) / 2 + 32);   /* 64 zero bytes after the frame */
    kram_load(FR_BARS, g_bars, sizeof(g_bars) / 2);

    for (;;) {
        cycle++;

        /* page 1 */
        s_rb_on = 0;
        rainbow_field();
        layers(1, 0, 0);
        text_clear();
        put_str(1, 10, "MEASURING...");
        vram_run();
        text_clear();
        vram_page();
        p = l;
        p = dec(p, cycle, 1);
        *p = 0;
        put_str(26, 10, "C");           /* cycle number */
        put_str(27, 10, l);
        wait_fields(12 * 60);

        /* page 2 */
        text_clear();
        put_str(1, 10, "T1  COLOUR  TOP: KING PALETTE");
        put_str(1, 212, "BOTTOM: RAINBOW, SAME Y U V");
        s_rb_frame = FR_BARS;
        s_rb_on = 1;
        layers(1, 1, 1);
        wait_shown(12 * 60);

        /* page 3 */
        tetsu_set_palette(0, 0x70CD);   /* backdrop magenta */
        layers(1, 0, 1);
        for (i = 0; i < (int)sizeof(s_gaps); i++) {
            u32 f0, f1, t;
            s_rb_on = 0;
            rainbow_field();
            gap_load(s_gaps[i], &f0, &f1);
            text_clear();
            p = l;
            p = dec(p, s_gaps[i], 2);
            *p = 0;
            put_str(1, 10, "T1  END GAP");
            put_str(13, 10, l);
            put_str(16, 10, "ZERO BYTES");
            put_str(1, 20, "BACKDROP: MAGENTA");
            s_rb_on = 1;
            for (t = 0; t < 5 * 60; t += 2) {
                s_rb_frame = (t & 2) ? f1 : f0;
                wait_shown(2);
            }
        }

        /* page 4 */
        s_rb_on = 0;
        rainbow_field();
        layers(1, 0, 0);
        text_clear();
        put_str(1, 10, "T1  BACKDROP: PALETTE 0 MAGENTA");
        wait_fields(6 * 60);
        tetsu_set_palette(0, 0x0088);
    }
    return 0;
}

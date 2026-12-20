/******************************************************************************/
/* Mednafen NEC PC-FX Emulation Module                                        */
/******************************************************************************/
/* hwcheck.h:
**  Hardware checks (pcfx.hwcheck): conditions that a real PC-FX handles
**  differently from Mednafen, found on the console with patches and homebrew.
**
** This program is free software; you can redistribute it and/or
** modify it under the terms of the GNU General Public License
** as published by the Free Software Foundation; either version 2
** of the License, or (at your option) any later version.
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU General Public License for more details.
**
** You should have received a copy of the GNU General Public License
** along with this program; if not, write to the Free Software Foundation, Inc.,
** 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
*/

#ifndef __MDFN_PCFX_HWCHECK_H
#define __MDFN_PCFX_HWCHECK_H

namespace MDFN_IEN_PCFX
{

// pcfx.hwcheck: 0 off, 1 report (log and on-screen tag; emulation unchanged), 2 strict
// (report, and do what the console does for the rules the console has confirmed).
enum
{
 HWCHECK_OFF = 0,
 HWCHECK_REPORT = 1,
 HWCHECK_STRICT = 2
};

enum
{
 HWC_ODD_STRIP = 0,	// RAINBOW strip header on an odd byte of KRAM
 HWC_STRIP_TAIL,	// no zero byte after the last strip of a RAINBOW transfer
 HWC_BIG_STRIP,		// RAINBOW strip larger than any on Hudson's Far East of Eden disc (information)
 HWC_STRIP_SHORT,	// RAINBOW strip whose data ran out before its picture was decoded
 HWC_NO_STRIP,		// RAINBOW found no strip header after earlier strips of a transfer
 HWC_NO_DATA,		// RAINBOW found no strip header at the start of a transfer (information)
 HWC_ROTATION_SLOTS,	// rotated KING BG0 without all 8 fetch slots of its KRAM bank
 HWC_VDC_EARLY_READ,	// HuC6270 VRAM read before the word asked for with MARR is ready (information)
 HWC_CD_WAIT,		// CD read that waits long for the drive (information)
 HWC_DECODE_RACE,	// RAINBOW decodes a strip the SCSI DMA has not finished writing
 HWC_STRIP_SPACING,	// no zero byte between two RAINBOW strips of a transfer
 HWC_COUNT
};

extern unsigned HWCheck_Mode;
extern uint32 HWCheck_Frame;	// frames emulated since the game was loaded

static INLINE bool HWCheck_On(void) { return HWCheck_Mode != HWCHECK_OFF; }
static INLINE bool HWCheck_Strict(void) { return HWCheck_Mode == HWCHECK_STRICT; }

// One occurrence of a rule.  The details are written to the log (rate-limited per rule)
// and the rule's tag is shown on screen for a few seconds.
void HWCheck_Report(unsigned rule, const char* format, ...) MDFN_FORMATSTR(gnu_printf, 2, 3);

}

#endif

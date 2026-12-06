/*
 * board.h - the two HSTX DVI boards galagino_dvi builds for
 *
 * DVI board: a Pico 2 with a DVI/HDMI connector on the HSTX pins, wired as
 * pico-snes', pico-scumm's and PicoGameDos' DVI board (frank-snes' M2
 * layout). Picture and sound go out over HDMI, controls are USB devices on
 * the Pico's own port, the console is UART0 (TX GP0, RX GP1).
 *
 * DVI_BOARD_OLIMEX (-DGALAGINO_BOARD=olimex): a Pico 2 on an Olimex
 * RP2040-PICO-PC. The same, but its HDMI lanes D1 and D2 are swapped (rev D
 * schematic, as pico-scumm's and PicoGameDos' olimex targets, which work on
 * the board). Its micro-USB socket only powers and charges (no data lines):
 * controls go on the Pico's port (OTG adapter or hub) and have power only
 * while that socket is plugged in. Its debug UART connector is UART0.
 * Unused: the 3.5 mm jack (PWM GP28/GP27; sound goes over HDMI), the SD
 * card, HDMI DDC/CEC, UEXT.
 */
#ifndef _BOARD_H_
#define _BOARD_H_

#if DVI_BOARD_OLIMEX
#define BOARD_NAME "OLIMEX"
#else
#define BOARD_NAME "DVI"
#endif

// HSTX: GPIO 12/13 clock -/+, then three pairs -/+ on 14/15, 16/17 and
// 18/19. HSTX_PAIR(l) is the pair (0-2) that carries TMDS lane l (D0 blue,
// D1 green, D2 red): in order on the DVI board, D2 on 16/17 and D1 on 18/19
// on the Olimex.
#define HSTX_FIRST_PIN 12
#if DVI_BOARD_OLIMEX
#define HSTX_PAIR(l) ((l) == 0 ? 0 : 3 - (l))
#else
#define HSTX_PAIR(l) (l)
#endif

#endif // _BOARD_H_

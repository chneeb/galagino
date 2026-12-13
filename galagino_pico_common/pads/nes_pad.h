#ifndef _NES_PAD_H_
#define _NES_PAD_H_

#include "hardware/pio.h"

// Original NES and SNES controllers on GPIOs (one PIO state machine each,
// up to two). NES and SNES pads are told apart by their extra bits.

// Adds a pad: clock, latch and data pin.
void nes_pad_init(PIO pio, unsigned clk, unsigned latch, unsigned data);

// call once per frame: collects the reading started one frame ago and
// starts the next, so no time is spent waiting on the controller
void nes_pad_poll(void);

// held buttons of all pads as BUTTON_* bits from emulation.h. Select+Start
// together give BUTTON_EXTRA (back to the menu) instead of coin and start.
unsigned char nes_pad_buttons(void);

// pad i: 0 = nothing (or an SNES pad with no button pressed), 1 NES, 2 SNES
int nes_pad_type(int i);

// pad i's last raw reading (16 bits as received, active low), for diagnostics
unsigned nes_pad_raw(int i);

#endif // _NES_PAD_H_

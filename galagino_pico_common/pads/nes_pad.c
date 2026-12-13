/*
 * nes_pad.c - original NES and SNES controllers, read by PIO (nes_pad.pio)
 *
 * Buttons in the order the pads send them, active low:
 *   NES:  A B Select Start Up Down Left Right, then 0s
 *   SNES: B Y Select Start Up Down Left Right A X L R, then 1s
 * The first eight mean the same on both, so A/B (SNES: B/Y, A/X) fire.
 * An unplugged pad reads all 1s (the data pin pulls up): nothing held.
 *
 * Power: pico-infonesPlus wires the pad to 5 V, and the user's pad works
 * that way, though the RP2040's pins aren't 5 V tolerant (a 1-2.2 kohm
 * resistor in series on the data line limits the current). A genuine 4021
 * also runs from 3.3 V.
 */

#include "nes_pad.h"

#include "pico/stdlib.h"
#include "hardware/clocks.h"

#include "Z80.h"          // pulls in emulation.h for the BUTTON_* bits
#include "nes_pad.pio.h"

#define MAX_PADS 2

static struct {
  PIO pio;
  unsigned sm;
  bool waiting;
  uint16_t held;          // pressed buttons, 1 = held, in the pad's order
  uint16_t raw;
  int type;
} pads[MAX_PADS];
static int npads = 0;

void nes_pad_init(PIO pio, unsigned clk, unsigned latch, unsigned data) {
  if(npads == MAX_PADS) return;
  static PIO loaded_pio = NULL;
  static unsigned offset;
  if(loaded_pio != pio) {
    offset = pio_add_program(pio, &nes_pad_program);
    loaded_pio = pio;
  }
  unsigned sm = (unsigned)pio_claim_unused_sm(pio, true);

  pio_sm_config c = nes_pad_program_get_default_config(offset);
  sm_config_set_sideset_pins(&c, clk);
  sm_config_set_set_pins(&c, latch, 1);
  sm_config_set_in_pins(&c, data);
  sm_config_set_in_shift(&c, true, false, 32);     // right: bit 16 = first
  sm_config_set_clkdiv(&c, clock_get_hz(clk_sys) / 1000000.0f);
  pio_gpio_init(pio, clk);
  pio_gpio_init(pio, latch);
  gpio_init(data);
  gpio_pull_up(data);
  pio_sm_set_pins_with_mask(pio, sm, 1u << clk, (1u << clk) | (1u << latch));
  pio_sm_set_pindirs_with_mask(pio, sm, (1u << clk) | (1u << latch),
                               (1u << clk) | (1u << latch) | (1u << data));
  pio_sm_init(pio, sm, offset, &c);
  pio_sm_set_enabled(pio, sm, true);

  pads[npads].pio = pio;
  pads[npads].sm = sm;
  pads[npads].waiting = false;
  pads[npads].held = 0;
  pads[npads].type = 0;
  npads++;
}

void nes_pad_poll(void) {
  for(int i=0;i<npads;i++) {
    PIO pio = pads[i].pio;
    unsigned sm = pads[i].sm;
    if(pads[i].waiting && !pio_sm_is_rx_fifo_empty(pio, sm)) {
      pads[i].raw = (uint16_t)(pio_sm_get(pio, sm) >> 16);
      uint16_t held = (uint16_t)~pads[i].raw;
      pads[i].waiting = false;
      if((held & 0xff00) == 0xff00) {          // trailing 0s: NES
        pads[i].type = 1;
        held &= 0xff;
      } else
        pads[i].type = held ? 2 : 0;           // trailing 1s: SNES or nothing
      pads[i].held = held;
    }
    if(!pads[i].waiting) {
      pio_sm_put(pio, sm, 0);
      pads[i].waiting = true;
    }
  }
}

unsigned char nes_pad_buttons(void) {
  unsigned char b = 0;
  for(int i=0;i<npads;i++) {
    uint16_t h = pads[i].held;
    if(h & 0x0010) b |= BUTTON_UP;
    if(h & 0x0020) b |= BUTTON_DOWN;
    if(h & 0x0040) b |= BUTTON_LEFT;
    if(h & 0x0080) b |= BUTTON_RIGHT;
    if(h & 0x0303) b |= BUTTON_FIRE;           // A B, SNES also A X
    bool select = h & 0x0004, start = h & 0x0008;
    if(select && start) b |= BUTTON_EXTRA;
    else {
      if(select) b |= BUTTON_COIN;
      if(start)  b |= BUTTON_START;
    }
  }
  return b;
}

int nes_pad_type(int i) {
  return i < npads ? pads[i].type : 0;
}

unsigned nes_pad_raw(int i) {
  return i < npads ? pads[i].raw : 0xffff;
}

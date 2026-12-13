/*
 * pio_dvi.h - 640x480 DVI/HDMI from PIO for the RP2040 and RP2350
 *
 * One bit per system clock (clk_sys = 10 x pixel clock), no frame buffer of
 * its own: the picture is src_w x src_h 8-bit pixels (a 256-colour
 * palette), each shown twice horizontally (2 * src_w wide, centred), its
 * rows placed on the 480 lines by a map (a row may cover several lines).
 * Rows are fetched and encoded just in time on core 1. See pio_dvi.c.
 */
#ifndef _PIO_DVI_H_
#define _PIO_DVI_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "pio_dvi_cfg.h"

#define PIO_DVI_LINES  480

// A 640x480 mode at ~60 Hz. Above 252 MHz the extra pixels go into the
// horizontal blanking at the standard line rate (PicoGameDos' RP2350-PiZero
// modes): not a CEA mode, some TVs may refuse it.
typedef struct {
  uint32_t sys_khz;               // clk_sys; the pixel clock is a tenth
  uint16_t h_front, h_sync, h_back;
  uint8_t vic;                    // CEA-861 VIC, 0 = none
  uint16_t acr_n;                 // HDMI audio clock regeneration N (CTS exact)
} pio_dvi_mode_t;

enum { PIO_DVI_252, PIO_DVI_315, PIO_DVI_360, PIO_DVI_384, PIO_DVI_MODES };
extern const pio_dvi_mode_t pio_dvi_modes[PIO_DVI_MODES];

typedef struct {
  uint8_t d0, d1, d2, clk;        // + pin of each pair (blue, green, red, clock); - is the next GPIO
} pio_dvi_pins_t;

// Sets the core voltage and clk_sys for the mode. Call first thing in main().
void pio_dvi_set_clock(const pio_dvi_mode_t *mode);

// Starts the stream on core 1 (launches it). vmap: the source row (0 to
// src_h - 1, rising) for each of the 480 lines, -1 = black. src_w a
// multiple of 4, at most PIO_DVI_MAX_W.
void pio_dvi_init(const pio_dvi_pins_t *pins, const pio_dvi_mode_t *mode,
                  int src_w, int src_h, const int16_t vmap[PIO_DVI_LINES]);

// Where the rows come from. row(y) returns src_w pixels (or NULL: black);
// frame() runs in the bottom border before the next frame's rows (swap
// buffers there). Both run on core 1 in an interrupt: keep them in RAM,
// short and free of flash calls.
void pio_dvi_set_rows(const uint8_t *(*row)(int y), void (*frame)(void));

// Called on core 1 whenever the interrupts let it (e.g. drawing). RAM only.
void pio_dvi_set_idle(void (*idle)(void));

// 256 colours, RGB 0-255; takes effect at the next frame.
void pio_dvi_set_palette(const uint8_t rgb[256][3]);

// One colour, at once (after a pending set_palette took effect): only for an
// index no row being shown uses yet, e.g. one assigned to a colour just
// met. Call from the core that draws, not from the row or frame function.
void pio_dvi_set_colour(int i, uint8_t r, uint8_t g, uint8_t b);

uint32_t pio_dvi_frame(void);     // frames sent so far

// Trouble counters since the last call (restarts, missed, late are totals):
// stream restarts (an interrupt came too late), lines without their HDMI
// packet, rows not encoded in time; the longest interrupt and the time the
// interrupts kept core 1 busy, in us.
typedef struct {
  uint32_t restarts, missed, late_rows;
  uint32_t enc_max_us, isr_max_us, busy_us;
} pio_dvi_stats_t;
void pio_dvi_get_stats(pio_dvi_stats_t *s);

#ifdef __cplusplus
}
#endif

#endif // _PIO_DVI_H_

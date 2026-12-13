/*
 * main.c - Galagino on the Waveshare RP2040-PiZero: DVI/HDMI from PIO
 *
 * The 224x288 arcade screen in the WIDE layout (every pixel twice across,
 * every row on 1.5 lines: 448x432 in the middle of 640x480) from the PIO
 * DVI driver in ../galagino_pico_common/pio_dvi, sound as HDMI audio at
 * 44.1 kHz.
 *
 * The cores split as on the ESP32:
 * - core 0 emulates (../galagino/emulation.c), paced by the DVI frames, and
 *   between frames renders the sound, serves USB and the console;
 * - core 1 runs the driver's scan-out interrupts and, in between (the
 *   driver's idle function), draws the latest emulated frame while core 0
 *   works on the next: sprites, the 36 tile rows in RGB565, each converted
 *   to 8-bit palette indices (convert.S) into one of two frame buffers. A frame that
 *   isn't finished in time is shown one frame later, and frames emulated
 *   meanwhile are skipped.
 *
 * Colours: every game's colours come from 8-bit PROM values (3-3-2 bits,
 * or 4-4-4 out of a 256-entry PROM for 1942), so at most 256 of them, all
 * distinct without blue's lowest bit. A 32 KB table on the other 15 bits
 * gives the palette index; a game's colours get indices as they first
 * appear. The menu (logos in
 * any colour, greyscale) uses a fixed RGB332 palette.
 *
 * Input: USB gamepads and keyboards on the native USB port (TinyUSB host,
 * ../galagino_pico_common/usb_host), up to two original NES or SNES pads
 * (PIO1; pins as pico-infonesPlus: clock / latch / data GP5 / GP9 / GP6
 * and GP10 / GP11 / GP12, 5 V as there, see nes_pad.c) and a NES Classic
 * Mini pad on I2C1 (SDA GP2, SCL GP3), all at once (../galagino_pico_common/pads). Console
 * on UART0 (GP0/GP1). The GALAGINO_CONSOLE build has the console on USB instead and takes keys
 * from it: w a s d, space = fire, 1 = start, 5 = coin, x = back to menu.
 *
 * Select+Start (Esc on a keyboard) held for a second in a game returns to
 * the menu; pressed again in the menu, it exits to uf2loader's SD card menu
 * (if installed; otherwise Galagino just restarts).
 */

#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/watchdog.h"

#include "Z80.h"      // also pulls in config.h (ours) and emulation.h
#include "galagino_core.h"
#include "pio_dvi.h"
#include "hdmi.h"
#ifndef GALAGINO_CONSOLE
#include "usb_input.h"
#endif
#include "nes_pad.h"
#include "i2c_pad.h"

#define W 224
#define H 288

// GALAGINO_DVI_MODE comes from CMake: PIO_DVI_252 / _315 / _360 / _384
#ifndef GALAGINO_DVI_MODE
#define GALAGINO_DVI_MODE PIO_DVI_360
#endif

// Waveshare RP2040-PiZero (uf2loader's boards/pizero.h): + pins of blue,
// green, red and the clock; - is the next GPIO
static const pio_dvi_pins_t pins = { 26, 24, 22, 28 };

// original NES/SNES pads (pico-infonesPlus' pins) and the NES Mini pad
#define NES_PAD1_CLK    5
#define NES_PAD1_LATCH  9
#define NES_PAD1_DATA   6
#define NES_PAD2_CLK   10
#define NES_PAD2_LATCH 11
#define NES_PAD2_DATA  12
#define I2C_PAD_SDA     2
#define I2C_PAD_SCL     3

#define AUDIO_VOLUME  40     // core samples are about +/- 512
#define AUDIO_QUEUED  1600   // samples kept in the HDMI ring (36 ms)

/* ------------------------------ frame buffers ----------------------------- */

static uint8_t fb[2][H][W];
static volatile int front = 0;            // buffer being shown
static volatile bool ready = false;       // the other one is finished

static const uint8_t *__not_in_flash_func(get_row)(int y) {
  return fb[front][y];
}

// driver frame function (core 1, bottom border): show a finished frame
static void __not_in_flash_func(frame_cb)(void) {
  if(ready) {
    front ^= 1;
    ready = false;
  }
}

/* -------------------------------- colours --------------------------------- */

// A byte per colour: the palette index of each big endian RGB565 pixel
// without blue's lowest bit (all game colours stay distinct: their blue has
// at most 4 bits), indexed as convert.S does.
#define LUT_KEY(be)  (((be) & 0xff) | ((be) >> 9) << 8)
#define LUT_NEW      255                  // game colour without an index yet
static uint8_t lut[32768];
static uint32_t lut_stop;                 // LUT_NEW in a game, 256 (never) in the menu
static uint8_t pal[256][3];
static int pal_used;                      // indices given out (game palettes)
static int pal_machine = -1;              // what the palette is set up for

int convert_run(const uint16_t *s, uint8_t *d, int n, const uint8_t *lut, uint32_t stop);   // convert.S

// the menu: index = RGB332, logos in any colour come out close enough
static void palette_menu(void) {
  for(int i=0;i<256;i++) {
    pal[i][0] = (uint8_t)(((i >> 5) & 7) * 255 / 7);
    pal[i][1] = (uint8_t)(((i >> 2) & 7) * 255 / 7);
    pal[i][2] = (uint8_t)((i & 3) * 255 / 3);
  }
  for(uint32_t k=0;k<32768;k++) {
    uint32_t be = (k & 0xff) | (k >> 8) << 9;
    uint32_t c = ((be >> 8) | (be << 8)) & 0xffff;
    lut[k] = (uint8_t)((c >> 13) << 5 | ((c >> 8) & 7) << 2 | ((c >> 3) & 3));
  }
  lut_stop = 256;
  pio_dvi_set_palette((const uint8_t (*)[3])pal);
}

// a game: black at 0, the rest given out as the colours appear
static void palette_game(void) {
  memset(pal, 0, sizeof(pal));
  memset(lut, LUT_NEW, sizeof(lut));
  lut[0] = 0;
  pal_used = 1;
  lut_stop = LUT_NEW;
  pio_dvi_set_palette((const uint8_t (*)[3])pal);
}

static uint32_t colours_over = 0;   // colours beyond 255 (should stay 0)

static uint32_t __attribute__((noinline)) new_colour(uint32_t be) {
  uint32_t c = ((be >> 8) | (be << 8)) & 0xffff;
  int r = (int)((c >> 11) * 255 + 15) / 31;
  int g = (int)(((c >> 5) & 63) * 255 + 31) / 63;
  int b = (int)((c & 31) * 255 + 15) / 31;
  uint32_t i;
  if(pal_used < LUT_NEW) {
    i = (uint32_t)pal_used++;
    pal[i][0] = (uint8_t)r, pal[i][1] = (uint8_t)g, pal[i][2] = (uint8_t)b;
    pio_dvi_set_colour((int)i, (uint8_t)r, (uint8_t)g, (uint8_t)b);
  } else {
    // full: the nearest one
    int best = 1 << 30;
    i = 0;
    for(int j=0;j<LUT_NEW;j++) {
      int dr = pal[j][0] - r, dg = pal[j][1] - g, db = pal[j][2] - b;
      int d = dr * dr + dg * dg + db * db;
      if(d < best) best = d, i = (uint32_t)j;
    }
    colours_over++;
  }
  lut[LUT_KEY(be)] = (uint8_t)i;
  return i;
}

static void __not_in_flash_func(convert)(const uint16_t *s, uint8_t *d, int n) {
  for(;;) {
    int m = n & ~3;
    int k = m ? convert_run(s, d, m, lut, lut_stop) : 0;
    s += k, d += k, n -= k;
    if(k == m) break;
    *d++ = (uint8_t)new_colour(*s++);
    n--;
  }
  while(n-- > 0) {
    uint32_t be = *s++, v = lut[LUT_KEY(be)];
    if(v == lut_stop) v = new_colour(be);
    *d++ = (uint8_t)v;
  }
}

/* ------------------------------ core 1: draw ------------------------------ */

static volatile uint32_t emu_done = 0;    // frames emulated (core 0)
static uint32_t drawn_of = 0;             // emu_done of the last frame drawn
static uint16_t strip[W * 8] __attribute__((aligned(4)));   // one tile row

// core 1 timings, for core 0's stats
static volatile uint32_t draw_us_sum, draw_us_max, draw_frames;

static void core1_draw(void) {
  uint32_t n = emu_done;
  if(n == drawn_of || ready) return;      // nothing new, or not shown yet
  bool skipped = n - drawn_of > 1;
  drawn_of = n;
  uint32_t t0 = time_us_32();

#ifndef SINGLE_MACHINE
  int m = machine;
#else
  int m = 1;
#endif
  if(m != pal_machine) {
#ifndef SINGLE_MACHINE
    if(m == MCH_MENU) palette_menu(); else
#endif
    palette_game();
    pal_machine = m;
  }

  uint8_t *dst = &fb[front ^ 1][0][0];
  core_prepare_frame();
  frame_buffer = strip;
  for(int row=0;row<36;row++) {
    core_render_line(row);
    convert(strip, dst + row * W * 8, W * 8);
  }
  core_frame_done(skipped);
  ready = true;

  uint32_t us = time_us_32() - t0;
  draw_us_sum += us;
  if(us > draw_us_max) draw_us_max = us;
  draw_frames++;
}

/* ------------------------------- board glue ------------------------------- */

#ifdef GALAGINO_CONSOLE
// keys from the USB console, each held for a while (no key-up events)
static uint32_t key_until[8];

static void console_keys(void) {
  int c;
  while((c = getchar_timeout_us(0)) >= 0) {
    int bit = -1, ms = 150;
    switch(c) {
      case 'a': bit = 0; break;               // BUTTON_LEFT
      case 'd': bit = 1; break;               // BUTTON_RIGHT
      case 'w': bit = 2; break;               // BUTTON_UP
      case 's': bit = 3; break;               // BUTTON_DOWN
      case ' ': bit = 4; break;               // BUTTON_FIRE
      case '1': bit = 5; break;               // BUTTON_START
      case '5': bit = 6; break;               // BUTTON_COIN
      case 'x': bit = 7; ms = 1500; break;    // BUTTON_EXTRA, held 1 s = menu
    }
    if(bit >= 0) key_until[bit] = time_us_32() + ms * 1000u;
  }
}

unsigned char platform_buttons(void) {
  unsigned char k = 0;
  uint32_t now = time_us_32();
  for(int b=0;b<8;b++)
    if((int32_t)(key_until[b] - now) > 0) k |= (unsigned char)(1 << b);
  return k | nes_pad_buttons() | i2c_pad_buttons();
}
#else
unsigned char platform_buttons(void) {
  return usb_input_buttons() | nes_pad_buttons() | i2c_pad_buttons();
}
#endif

/* -------------------------------- uf2loader ------------------------------- */

#ifndef SINGLE_MACHINE
// uf2loader (github.com/pelrun/uf2loader) takes a boot command from the
// watchdog scratch registers: magic in scratch[0], mode in scratch[1],
// argument in scratch[2]; mode 1 starts its SD card menu. Without uf2loader
// nothing reads them and the reboot restarts Galagino. (As the PicoCalc port.)
#define UF2LOADER_MAGIC    0xe98cc638u
#define UF2LOADER_BOOT_SD  1u

static void exit_to_uf2loader(void) {
  printf("exit: to uf2loader\n");
  sleep_ms(20);
  watchdog_hw->scratch[1] = UF2LOADER_BOOT_SD;
  watchdog_hw->scratch[2] = 0;
  watchdog_hw->scratch[0] = UF2LOADER_MAGIC;
  watchdog_reboot(0, 0, 0);   // pc = 0 leaves scratch[0..3] untouched
  while(1) tight_loop_contents();
}

// Select+Start (Esc on a keyboard) in the game menu. Holding them in a game
// reboots into the menu, so a new press is needed: they must first be seen
// up in the menu for half a second.
static void menu_exit_check(void) {
  static int up_frames = 0;
  if(machine != MCH_MENU) {
    up_frames = 0;
    return;
  }
  if(!(platform_buttons() & BUTTON_EXTRA)) {
    if(up_frames < 30) up_frames++;
  } else if(up_frames >= 30)
    exit_to_uf2loader();
}
#endif

/* --------------------------------- audio ---------------------------------- */

// the core renders at 24 kHz (DK: 11765 Hz); resample to 44.1 kHz linearly
static uint32_t resample_step = ((uint32_t)CORE_AUDIO_RATE << 16) / HDMI_AUDIO_RATE;
static uint32_t resample_phase = 0;
static int16_t core_buf[64];
static int core_pos = 64;
static int16_t prev_sample = 0, cur_sample = 0;

void platform_audio_set_rate(unsigned rate) {
  resample_step = ((uint32_t)rate << 16) / HDMI_AUDIO_RATE;
}

static inline int16_t next_core_sample(void) {
  if(core_pos == 64) {
    core_audio_render(core_buf, 64);
    core_pos = 0;
  }
  return core_buf[core_pos++];
}

static void audio_fill(void) {
  static int16_t out[256];
  uint32_t queued = 2047 - hdmi_audio_space();
  while(queued < AUDIO_QUEUED) {
    uint32_t n = AUDIO_QUEUED - queued;
    if(n > 256) n = 256;
    for(uint32_t i=0;i<n;i++) {
      resample_phase += resample_step;
      while(resample_phase >= 0x10000) {
        resample_phase -= 0x10000;
        prev_sample = cur_sample;
        cur_sample = next_core_sample();
      }
      int v = prev_sample + (((cur_sample - prev_sample) * (int)resample_phase) >> 16);
      v *= AUDIO_VOLUME;
      if(v > 32767) v = 32767;
      if(v < -32768) v = -32768;
      out[i] = (int16_t)v;
    }
    hdmi_audio_write(out, n);
    queued += n;
  }
}

/* --------------------------------- stats ---------------------------------- */

static uint32_t emu_us_sum = 0, emu_us_max = 0, emu_frames = 0;

static const char *const pad_names[3] = { "-", "NES", "SNES" };

static void print_stats(void) {
  static uint32_t last = 0, last_frame = 0, last_restarts = 0, last_late = 0, last_missed = 0, last_dry = 0;
  uint32_t now = time_us_32();
  if(now - last < 2000000) return;
  float secs = (now - last) / 1e6f;
  last = now;

  pio_dvi_stats_t s;
  pio_dvi_get_stats(&s);
  uint32_t f = pio_dvi_frame(), dry = hdmi_audio_dry;
  uint32_t dn = draw_frames, dsum = draw_us_sum, dmax = draw_us_max;
  draw_frames = 0, draw_us_sum = 0, draw_us_max = 0;

  const unsigned char *ir = i2c_pad_raw();
  printf("machine %d: %.1f fps shown of %.1f | emu avg %lu max %lu us | draw avg %lu max %lu us | "
         "core1 irq %u%% | late rows %lu, missed %lu, restarts %lu | audio dry %lu | colours %d%s | "
         "pads %s %04x %s %04x, i2c %s %02x%02x%02x%02x%02x%02x%02x%02x, buttons %02x\n",
#ifndef SINGLE_MACHINE
         machine,
#else
         1,
#endif
         dn / secs, (f - last_frame) / secs,
         (unsigned long)(emu_frames ? emu_us_sum / emu_frames : 0), (unsigned long)emu_us_max,
         (unsigned long)(dn ? dsum / dn : 0), (unsigned long)dmax,
         (unsigned)(s.busy_us / (secs * 1e4f)),
         (unsigned long)(s.late_rows - last_late), (unsigned long)(s.missed - last_missed),
         (unsigned long)(s.restarts - last_restarts), (unsigned long)(dry - last_dry),
         pal_machine > 0 ? pal_used : 256, colours_over ? " (over 256!)" : "",
         pad_names[nes_pad_type(0)], nes_pad_raw(0), pad_names[nes_pad_type(1)], nes_pad_raw(1),
         i2c_pad_connected() ? "ok" : "none", ir[0], ir[1], ir[2], ir[3], ir[4], ir[5], ir[6], ir[7],
         platform_buttons());

  last_frame = f, last_late = s.late_rows, last_missed = s.missed;
  last_restarts = s.restarts, last_dry = dry;
  emu_us_sum = emu_us_max = emu_frames = 0;
}

/* ------------------------- emulation frame hooks -------------------------- */

static uint32_t last_dvi_frame = 0;
static uint32_t emu_started = 0;          // 0 = not measuring (booting)

static void between_frames(void) {
#ifdef GALAGINO_CONSOLE
  console_keys();
#else
  usb_input_task();
#endif
  nes_pad_poll();
  i2c_pad_poll();
#ifndef SINGLE_MACHINE
  menu_exit_check();
#endif
  audio_fill();
  print_stats();
}

// emulate_frame() calls this (ulTaskNotifyTake in esp32_compat.h) after each
// frame: hand it to core 1, then wait for the next DVI frame (60 Hz pacing)
void galagino_wait_vblank(void) {
  uint32_t now = time_us_32();
  if(emu_started) {
    uint32_t us = now - emu_started;
    emu_us_sum += us;
    if(us > emu_us_max) emu_us_max = us;
    emu_frames++;
  }
  emu_done++;

  between_frames();
  while(pio_dvi_frame() == last_dvi_frame) {
    audio_fill();
    tight_loop_contents();
  }
  last_dvi_frame = pio_dvi_frame();
  emu_started = time_us_32();
}

// emulate_frame() calls this instead while a game boots
void galagino_idle(unsigned ms) {
  sleep_ms(ms);
  emu_started = 0;
  uint32_t f = pio_dvi_frame();
  if(f != last_dvi_frame) {
    last_dvi_frame = f;
    emu_done++;
    between_frames();
  }
}

/* ---------------------------------- main ---------------------------------- */

int main(void) {
  const pio_dvi_mode_t *mode = &pio_dvi_modes[GALAGINO_DVI_MODE];
  pio_dvi_set_clock(mode);
  stdio_init_all();
  printf("Galagino RP2040-PiZero (PIO DVI): sys %lu Hz\n", (unsigned long)clock_get_hz(clk_sys));

  prepare_emulation();       // allocates memory[], resets the CPUs

#if defined(SINGLE_MACHINE) && defined(ENABLE_DKONG)
  platform_audio_set_rate(CORE_AUDIO_RATE_DKONG);
#endif

  // WIDE: rows 1.5x on lines 24-455
  static int16_t vmap[PIO_DVI_LINES];
  for(int v=0;v<PIO_DVI_LINES;v++)
    vmap[v] = (v < 24 || v >= 24 + 432) ? -1 : (int16_t)((v - 24) * 2 / 3);

  pio_dvi_set_rows(get_row, frame_cb);
  pio_dvi_set_idle(core1_draw);
  audio_fill();
  pio_dvi_init(&pins, mode, W, H, vmap);
#ifndef GALAGINO_CONSOLE
  usb_input_init();
#endif
  nes_pad_init(pio1, NES_PAD1_CLK, NES_PAD1_LATCH, NES_PAD1_DATA);
  nes_pad_init(pio1, NES_PAD2_CLK, NES_PAD2_LATCH, NES_PAD2_DATA);
  i2c_pad_init(i2c1, I2C_PAD_SDA, I2C_PAD_SCL);
  last_dvi_frame = pio_dvi_frame();

  while(true)
    emulate_frame();
}

/*
 * dvitest.c - step 1 of the RP2040-PiZero port: the PIO DVI driver alone
 *
 * A 224x288 test picture in Galagino's WIDE layout (each pixel twice
 * horizontally, each row on 1.5 lines: 448x432 in the middle of 640x480),
 * redrawn by core 0 every frame into one of two 8-bit buffers, and a
 * 440 Hz tone over HDMI audio. Stats on screen and on the USB console.
 *
 * Console keys: 1 = 252 MHz (standard 640x480p60), 2 = 315, 3 = 360,
 * 4 = 384 MHz (the same line rate, wider blanking); the board restarts in
 * that mode (kept in a watchdog scratch register, lost on power cycle).
 * The power-on mode is DVITEST_MODE: build dvitest_315/_360/_384 for the others.
 *
 * The picture: a white frame on the outermost rows and columns (all must
 * show), colour bars, red/green/blue ramps, all 256 colours, 1-pixel lines
 * (horizontal left, vertical right) and a bouncing box (smooth = 60 Hz,
 * no tearing).
 */

#include <stdio.h>
#include <string.h>
#include <math.h>

#include "pico/stdlib.h"
#include "hardware/watchdog.h"

#include "pio_dvi.h"
#include "hdmi.h"
#include "font_8x8.h"

#define W 224
#define H 288

// Waveshare RP2040-PiZero (uf2loader's boards/pizero.h): + pins of blue,
// green, red and the clock; - is the next GPIO
static const pio_dvi_pins_t pins = { 26, 24, 22, 28 };

#define SCRATCH_MAGIC 0x44564954u   // "DVIT"

static uint8_t fb[2][H][W];
static volatile int front = 0;
static volatile bool ready = false;   // the back buffer is finished

static const uint8_t *__not_in_flash_func(get_row)(int y) {
  return fb[front][y];
}

static void __not_in_flash_func(frame_cb)(void) {
  if(ready) {
    front ^= 1;
    ready = false;
  }
}

/* -------------------------------- picture -------------------------------- */

// palette: index = RGB332
#define C_BLACK   0x00
#define C_WHITE   0xff
#define C_RED     0xe0
#define C_GREEN   0x1c
#define C_BLUE    0x03
#define C_YELLOW  0xfc
#define C_CYAN    0x1f
#define C_MAGENTA 0xe3
#define C_GREY    0x92

static void text(uint8_t (*f)[W], int x, int y, const char *s, uint8_t c) {
  for(; *s && x + 8 <= W; s++, x += 8) {
    unsigned ch = (unsigned char)*s;
    if(ch <= 32 || ch > 126) continue;
    for(int gy=0;gy<8;gy++) {
      uint8_t bits = font_8x8[(ch - 32) + gy * 95];
      for(int b=0;b<8;b++)
        if(bits & (1 << b)) f[y + gy][x + b] = c;
    }
  }
}

static char stat_line[6][32];

static void draw(uint8_t (*f)[W], uint32_t t) {
  memset(f, C_BLACK, W * H);
  static const uint8_t bars[8] = { C_WHITE, C_YELLOW, C_CYAN, C_GREEN, C_MAGENTA, C_RED, C_BLUE, C_GREY };
  for(int y=8;y<64;y++)
    for(int x=0;x<W;x++) f[y][x] = bars[x / 28];
  for(int y=64;y<88;y++)  for(int x=0;x<W;x++) f[y][x] = (uint8_t)((x * 8 / W) << 5);
  for(int y=88;y<112;y++) for(int x=0;x<W;x++) f[y][x] = (uint8_t)((x * 8 / W) << 2);
  for(int y=112;y<136;y++) for(int x=0;x<W;x++) f[y][x] = (uint8_t)(x * 4 / W);
  for(int y=136;y<144;y++) for(int x=0;x<W;x++) f[y][x] = (uint8_t)(x * 256 / W);
  for(int y=144;y<176;y++)
    for(int x=0;x<W;x++)
      f[y][x] = (x < W / 2 ? (y & 1) : (x & 1)) ? C_WHITE : C_BLACK;
  // bouncing box in the lower part
  int span = W - 2 - 16, p = (int)(t % (2 * span));
  int bx = 1 + (p < span ? p : 2 * span - p);
  for(int y=180;y<196;y++) for(int x=bx;x<bx+16;x++) f[y][x] = C_YELLOW;
  for(int i=0;i<6;i++) text(f, 4, 204 + i * 12, stat_line[i], i ? C_WHITE : C_CYAN);
  // the outermost rows and columns
  for(int x=0;x<W;x++) f[0][x] = f[H - 1][x] = C_WHITE;
  for(int y=0;y<H;y++) f[y][0] = f[y][W - 1] = C_WHITE;
}

/* --------------------------------- audio --------------------------------- */

static int16_t sine[256];
static uint32_t phase, phase_step;

static void audio_fill(void) {
  int16_t buf[64];
  while(hdmi_audio_space() >= 64) {
    for(int i=0;i<64;i++) {
      buf[i] = sine[phase >> 24];
      phase += phase_step;
    }
    hdmi_audio_write(buf, 64);
  }
}

/* --------------------------------- main ---------------------------------- */

int main(void) {
#ifndef DVITEST_MODE
#define DVITEST_MODE PIO_DVI_252
#endif
  int mode = DVITEST_MODE;
  if(watchdog_hw->scratch[0] == SCRATCH_MAGIC && watchdog_hw->scratch[1] < PIO_DVI_MODES)
    mode = (int)watchdog_hw->scratch[1];
  const pio_dvi_mode_t *m = &pio_dvi_modes[mode];
  pio_dvi_set_clock(m);
  stdio_init_all();

  for(int i=0;i<256;i++) sine[i] = (int16_t)(6000.0f * sinf(i * 6.2831853f / 256));
  phase_step = (uint32_t)(440.0 * 4294967296.0 / HDMI_AUDIO_RATE);

  static uint8_t pal[256][3];
  for(int i=0;i<256;i++) {
    pal[i][0] = (uint8_t)(((i >> 5) & 7) * 255 / 7);
    pal[i][1] = (uint8_t)(((i >> 2) & 7) * 255 / 7);
    pal[i][2] = (uint8_t)((i & 3) * 255 / 3);
  }

  // WIDE: rows 1.5x on lines 24-455
  static int16_t vmap[PIO_DVI_LINES];
  for(int v=0;v<PIO_DVI_LINES;v++)
    vmap[v] = (v < 24 || v >= 24 + 432) ? -1 : (int16_t)((v - 24) * 2 / 3);

  snprintf(stat_line[0], sizeof(stat_line[0]), "DVITEST %lu MHZ", (unsigned long)(m->sys_khz / 1000));
  draw(fb[0], 0);
  draw(fb[1], 0);
  pio_dvi_set_palette((const uint8_t (*)[3])pal);
  pio_dvi_set_rows(get_row, frame_cb);
  audio_fill();
  pio_dvi_init(&pins, m, W, H, vmap);

  uint32_t t = 0, last_us = time_us_32(), last_frame = pio_dvi_frame();
  uint32_t draw_max = 0, draw_sum = 0, draws = 0;
  for(;;) {
    uint32_t f = pio_dvi_frame();
    while(pio_dvi_frame() == f) {
      audio_fill();
      int c = getchar_timeout_us(0);
      if(c >= '1' && c < '1' + PIO_DVI_MODES) {
        printf("switching to %lu MHz\n", (unsigned long)(pio_dvi_modes[c - '1'].sys_khz / 1000));
        sleep_ms(50);
        watchdog_hw->scratch[0] = SCRATCH_MAGIC;
        watchdog_hw->scratch[1] = (uint32_t)(c - '1');
        watchdog_reboot(0, 0, 0);
      }
    }
    if(!ready) {
      uint32_t t0 = time_us_32();
      draw(fb[front ^ 1], t++);
      ready = true;
      uint32_t dt = time_us_32() - t0;
      draw_sum += dt, draws++;
      if(dt > draw_max) draw_max = dt;
    }

    uint32_t now = time_us_32();
    if(now - last_us >= 2000000) {
      pio_dvi_stats_t s;
      pio_dvi_get_stats(&s);
      uint32_t frames = pio_dvi_frame() - last_frame;
      float secs = (now - last_us) / 1e6f;
      last_frame = pio_dvi_frame();
      last_us = now;
      unsigned busy = (unsigned)(s.busy_us / (secs * 1e4f));
      snprintf(stat_line[1], sizeof(stat_line[1]), "FPS %.2f CORE1 %u%%", frames / secs, busy);
      snprintf(stat_line[2], sizeof(stat_line[2]), "ROWS MAX %luUS", (unsigned long)s.enc_max_us);
      snprintf(stat_line[3], sizeof(stat_line[3]), "LATE %lu MISS %lu", (unsigned long)s.late_rows, (unsigned long)s.missed);
      snprintf(stat_line[4], sizeof(stat_line[4]), "RESTART %lu DRY %lu", (unsigned long)s.restarts, (unsigned long)hdmi_audio_dry);
      snprintf(stat_line[5], sizeof(stat_line[5]), "DRAW %lu/%luUS", (unsigned long)(draws ? draw_sum / draws : 0), (unsigned long)draw_max);
      printf("%lu MHz: %.2f fps, core1 busy %u%%, row irq max %lu us, isr max %lu us, "
             "late rows %lu, missed packets %lu, restarts %lu, audio dry %lu, draw avg %lu max %lu us\n",
             (unsigned long)(m->sys_khz / 1000), frames / secs, busy, (unsigned long)s.enc_max_us,
             (unsigned long)s.isr_max_us, (unsigned long)s.late_rows, (unsigned long)s.missed,
             (unsigned long)s.restarts, (unsigned long)hdmi_audio_dry,
             (unsigned long)(draws ? draw_sum / draws : 0), (unsigned long)draw_max);
      draw_sum = draws = draw_max = 0;
    }
  }
}

/*
 * main.c - headless Galagino benchmark for the RP2040 (and RP2350)
 *
 * Runs each machine at each system clock in its own boot (a watchdog reboot
 * between runs gives every game a clean start) and keeps the results in
 * RAM that survives the reboot. A run that hangs or crashes (the clock too
 * high for the chip) is caught by the watchdog and marked FAILED. When all
 * runs are done, the table is printed over USB every 5 s.
 *
 * Per emulated frame, after the game has booted (game_started) and a 30 s
 * warm-up, it times:
 *   emu   emulate_frame(): the Z80s / i8048, as core 0 would run them
 *   draw  core_prepare_frame() + the 36 tile rows into a 224x8 strip
 *   conv  the strip's RGB565 pixels into an 8-bit frame buffer through a
 *         4 KB RGB444 look-up table (the planned RP2040 DVI pipeline)
 *   snd   core_audio_render() for one frame's samples
 * No input: the games run their attract mode.
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "pico/stdlib.h"
#include "hardware/vreg.h"
#include "hardware/clocks.h"
#include "hardware/watchdog.h"

#include "galagino_core.h"

void prepare_emulation(void);
void emulate_frame(void);
void audio_dkong_bitrate(char is_dkong);
extern signed char machine;
extern char game_started;

#define N_CLK      3
#define N_MACH     6
#define FRAMES     1200       // 20 s of game time per run, after boot
#define BOOT_LIMIT 4000       // frames to wait for game_started
#define WARMUP     1800       // 30 s run but not measured (DK and 1942 flag
                              // game_started at once, during their self-test)

static const uint32_t clk_khz[N_CLK] = { 252000, 315000, 360000 };
static const char *const names[N_MACH + 1] = {
  "menu", "Pac-Man", "Galaga", "DonkeyKong", "Frogger", "Digdug", "1942"
};

enum { ST_NOT_RUN, ST_RUNNING, ST_DONE, ST_FAILED, ST_NO_BOOT };

typedef struct { uint32_t sum, max; } stat_t;
typedef struct {
  uint32_t state, frames, boot_frames, warm;
  stat_t emu, draw, conv, snd, total;
} result_t;

typedef struct {
  uint32_t magic, next;
  result_t r[N_CLK][N_MACH];
} bench_t;

// survives the watchdog reboot between runs (not a power cycle); a new
// build gets a new magic, so flashing it starts over
static bench_t __uninitialized_ram(bench);
#define MAGIC (0x6a1a0000u ^ ((uint32_t)__TIME__[0] << 20) ^ ((uint32_t)__TIME__[1] << 16) ^ \
               ((uint32_t)__TIME__[3] << 12) ^ ((uint32_t)__TIME__[4] << 8) ^ \
               ((uint32_t)__TIME__[6] << 4) ^ (uint32_t)__TIME__[7])

/* ------------------------- hooks the core needs -------------------------- */

unsigned char platform_buttons(void) { return 0; }

static unsigned audio_rate = CORE_AUDIO_RATE;
void platform_audio_set_rate(unsigned rate) { audio_rate = rate; }

// no pacing: run as fast as possible, time each part
void galagino_wait_vblank(void) { }
void galagino_idle(unsigned ms) { (void)ms; }

/* ------------------------------- measuring ------------------------------- */

static uint16_t strip[224 * 8] __attribute__((aligned(4)));
static uint8_t fb8[288][224];
static uint8_t lut444[4096];
static int16_t snd_buf[64];

static inline void add(stat_t *s, uint32_t us) {
  s->sum += us;
  if(us > s->max) s->max = us;
}

static void run(int ci, int mi) {
  result_t *r = &bench.r[ci][mi];
  memset(r, 0, sizeof(*r));
  r->state = ST_RUNNING;

  for(int i=0;i<4096;i++) lut444[i] = (uint8_t)(i * 37);

  prepare_emulation();
  extern unsigned long master_attract_timeout;
  master_attract_timeout = 0;
  machine = mi + 1;
  audio_dkong_bitrate(machine == 3);       // MCH_DKONG

  uint32_t owed = 0;                       // audio samples owed, x60
  for(int f=0; r->frames < FRAMES; f++) {
    watchdog_update();
    bool booted = game_started;
    if(!booted && f >= BOOT_LIMIT) {
      r->state = ST_NO_BOOT;
      return;
    }

    uint32_t t0 = time_us_32();
    emulate_frame();
    uint32_t t1 = time_us_32();

    // drawing and sound only once the game runs, as the ports do
    if(!booted) { r->boot_frames++; continue; }

    uint32_t conv_us = 0;
    core_prepare_frame();
    frame_buffer = strip;
    uint32_t td = time_us_32();
    for(int row=0;row<36;row++) {
      core_render_line(row);
      uint32_t tc = time_us_32();
      for(int y=0;y<8;y++) {
        const uint16_t *s = strip + y * 224;
        uint8_t *d = fb8[row * 8 + y];
        for(int x=0;x<224;x++) {
          uint16_t be = s[x];
          uint16_t c = (be >> 8) | (be << 8);          // big endian RGB565
          d[x] = lut444[((c >> 4) & 0xf00) | ((c >> 3) & 0x0f0) | ((c >> 1) & 0x00f)];
        }
      }
      conv_us += time_us_32() - tc;
    }
    uint32_t t2 = time_us_32();

    owed += audio_rate;
    while(owed >= 64 * 60) {
      core_audio_render(snd_buf, 64);
      owed -= 64 * 60;
    }
    uint32_t t3 = time_us_32();
    core_frame_done(false);

    if(r->warm < WARMUP) { r->warm++; continue; }
    add(&r->emu, t1 - t0);
    add(&r->draw, (t2 - td) - conv_us + (td - t1));
    add(&r->conv, conv_us);
    add(&r->snd, t3 - t2);
    add(&r->total, t3 - t0);
    r->frames++;
  }
  r->state = ST_DONE;
}

/* ------------------------------- reporting ------------------------------- */

static void pr(const stat_t *s, uint32_t n) {
  printf(" %6lu %6lu |", n ? s->sum / n : 0, s->max);
}

static void report(void) {
  printf("\nGalagino benchmark, %s, flash clk_sys/%d, %d frames per run after %d s warm-up (attract mode)\n",
#if PICO_RP2040
         "RP2040",
#else
         "RP2350",
#endif
         PICO_FLASH_SPI_CLKDIV, FRAMES, WARMUP / 60);
  printf("all times in us per frame, avg and max; 60 Hz = 16667 us\n");
  printf("MHz  machine    |    emu    max |   draw    max |   conv    max |    snd    max |  total    max | boot\n");
  for(int c=0;c<N_CLK;c++)
    for(int m=0;m<N_MACH;m++) {
      const result_t *r = &bench.r[c][m];
      printf("%3lu  %-10s |", clk_khz[c] / 1000, names[m + 1]);
      if(r->state == ST_DONE) {
        pr(&r->emu, r->frames); pr(&r->draw, r->frames); pr(&r->conv, r->frames);
        pr(&r->snd, r->frames); pr(&r->total, r->frames);
        printf(" %lu\n", r->boot_frames);
      } else
        printf(" %s\n", r->state == ST_FAILED ? "FAILED (hang or crash: clock too high?)" :
                        r->state == ST_NO_BOOT ? "did not boot" : "not run");
    }
}

/* --------------------------------- main ---------------------------------- */

static void set_clock(uint32_t khz) {
#if PICO_RP2040
  vreg_set_voltage(khz > 260000 ? VREG_VOLTAGE_1_30 : VREG_VOLTAGE_1_20);
#else
  vreg_set_voltage(khz > 300000 ? VREG_VOLTAGE_1_30 : VREG_VOLTAGE_1_20);
#endif
  sleep_ms(10);
  set_sys_clock_khz(khz, true);
}

int main(void) {
  if(bench.magic != MAGIC) {
    memset(&bench, 0, sizeof(bench));
    bench.magic = MAGIC;
  }

  uint32_t idx = bench.next;
  if(idx < N_CLK * N_MACH) {
    int ci = idx / N_MACH, mi = idx % N_MACH;
    result_t *r = &bench.r[ci][mi];
    if(r->state == ST_RUNNING)            // the watchdog ended the last try
      r->state = ST_FAILED;
    else {
      set_clock(clk_khz[ci]);
      watchdog_enable(2000, true);
      run(ci, mi);
    }
    bench.next = idx + 1;
    watchdog_reboot(0, 0, 1);
    while(true) tight_loop_contents();
  }

  set_clock(clk_khz[0]);
  stdio_init_all();
  while(true) {
    sleep_ms(5000);
    report();
  }
}

/*
 * pio_dvi.c - 640x480 DVI/HDMI from PIO for the RP2040 and RP2350
 *
 * After PicoGameDos' boards/pizero/lcd.c (same author, MIT), which runs the
 * RP2350-PiZero; changed for Galagino: 8-bit pixels with a 256-colour
 * palette, a source width below 320 with black margins, rows placed on the
 * lines by a map, the mode chosen at run time, and the RP2040.
 *
 * TMDS goes out from PIO, one bit per system clock (tmds.pio, PicoDVI's
 * serialiser); the clock lane from a PWM slice. Every lane has a data DMA
 * channel feeding its state machine and a control channel that loads the
 * data channel from a list of blocks (address, count, ctrl), PicoDVI's
 * scheme. Porches, syncs, preambles, black and the margins are one word
 * read over and over, so the blanking needs no buffers. A pixel is shown
 * twice: a word of two TMDS symbols per lane, the colour's even value then
 * the odd one, which leaves the line DC balanced (PicoDVI's trick), so the
 * 256 colours are encoded once per palette and a row is a table look-up per
 * pixel and lane into one of four row buffers.
 *
 * A line's list ends with its longest block: the pixels of an active line
 * (its right margin goes at the start of the next line's list), the back
 * porch and blank picture of a blank one. The DMA interrupt comes when the
 * block before it ends and points the control channels at the next line's
 * list; a list ends in a null block, so an interrupt too late stops the
 * lanes and the stream restarts at the top of a frame (restarts).
 *
 * Interrupts, all on core 1:
 * - DMA (highest): once per line, as above; also queues the jobs below.
 * - packets (middle): hdmi.c's packet for the line after next into one of
 *   three island buffers (it sits at the start of the hsync pulse; not ready
 *   in time: the line goes without, missed).
 * - rows (low): every row up to the one shown LEAD lines ahead is fetched
 *   (row function) and encoded; the frame function (and a new palette) in
 *   the bottom border.
 * Core 1's loop runs the idle function in between.
 *
 * Everything core 1 runs is in RAM (flash stalls while core 0 misses the
 * XIP cache); so are the lists, row buffers and the words the DMA repeats.
 */
#include "pio_dvi.h"

#include <string.h>

#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/pio.h"
#include "hardware/pwm.h"
#include "hardware/structs/bus_ctrl.h"
#include "hardware/structs/nvic.h"
#include "hardware/structs/pads_bank0.h"
#include "hardware/sync.h"
#include "hardware/vreg.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"

#include "hdmi.h"
#include "tmds.pio.h"

const pio_dvi_mode_t pio_dvi_modes[PIO_DVI_MODES] = {
  // standard 640x480p60: 800 a line, 31.469 kHz, 59.94 Hz
  [PIO_DVI_252] = { 252000,  16,  96,  48, 1, 6272 },
  // the same line and frame rate, the extra pixels in the blanking
  [PIO_DVI_315] = { 315000, 120, 120, 120, 0, 6272 },   // 1000 a line, 60.00 Hz
  [PIO_DVI_360] = { 360000, 160, 138, 206, 0, 6272 },   // 1144 a line, 59.94 Hz
  [PIO_DVI_384] = { 384000, 192, 146, 242, 0, 6174 },   // 1220 a line, 59.95 Hz (6272: no whole CTS)
};

#define H_ACTIVE 640
#define V_ACTIVE PIO_DVI_LINES
#define V_FRONT  10
#define V_SYNC   2
#define V_BACK   33
#define V_TOTAL  (V_ACTIVE + V_FRONT + V_SYNC + V_BACK)
#define V_SYNC0  (V_ACTIVE + V_FRONT)    // first vsync line (line 0 = first visible)
#define V_PKT0   (V_SYNC0 + V_SYNC)      // first back porch line: hdmi.c's line 0
#define PREAMBLE 8
#define GUARD    2
#define ISLAND   HDMI_ISLAND_WORDS       // 36 symbols: guard, packet, guard
#define NBUF     4                       // row buffers
#define LEAD     2                       // rows are encoded for the line LEAD lines ahead

#define PIO_DVI pio0

// ─── Symbols ──────────────────────────────────────────────────────────────

// TMDS control symbols: lane 0 carries hsync (bit 0) and vsync (bit 1), both
// active low here; lanes 1 and 2 the preambles' CTL bits.
#define CTRL_00 0x354u
#define CTRL_01 0x0abu
#define CTRL_10 0x154u
#define CTRL_11 0x2abu
#define PAIR(s) ((uint32_t) (s) | (uint32_t) (s) << 10)

// The words the DMA repeats, per lane.
enum { W_IDLE, W_HSYNC, W_VIDLE, W_VSYNC, W_VPRE, W_IPRE, W_VGUARD, W_BLACK, NWORDS };
static uint32_t words[NWORDS][3];

// Ones in a byte (no libgcc call).
static inline int ones8(uint32_t v) {
  v = v - (v >> 1 & 0x55);
  v = (v & 0x33) + (v >> 2 & 0x33);
  return (int) ((v + (v >> 4)) & 0x0f);
}

// TMDS (DVI 1.0, 3.2.2): data byte d with the running disparity *cnt.
static uint32_t tmds_symbol(const uint32_t d, int *cnt) {
  const int n1 = ones8(d);
  const bool xnor = n1 > 4 || (n1 == 4 && !(d & 1));
  uint32_t qm = d & 1;
  for (int i = 1; i < 8; i++) qm |= (((qm >> (i - 1)) ^ (d >> i) ^ xnor) & 1) << i;
  const int ones = ones8(qm & 0xff), zeros = 8 - ones;
  const uint32_t q8 = xnor ? 0 : 0x100;
  if (*cnt == 0 || ones == zeros) {
    *cnt += xnor ? zeros - ones : ones - zeros;
    return (xnor ? 0x200 | (~qm & 0xff) : qm) | q8;
  }
  if ((*cnt > 0 && ones > zeros) || (*cnt < 0 && zeros > ones)) {
    *cnt += 2 * !xnor + zeros - ones;
    return 0x200 | q8 | (~qm & 0xff);
  }
  *cnt += -2 * xnor + ones - zeros;
  return q8 | qm;
}

// A doubled pixel from a balanced line: d's even value, then the odd one,
// leaves the line balanced again (PicoDVI's tmds_table_gen.py); the
// colour's lowest bit is lost, which nobody sees.
static uint32_t tmds_pair(const uint32_t d) {
  int cnt = 0;
  const uint32_t a = tmds_symbol(d & 0xfe, &cnt);
  return a | tmds_symbol(d | 1, &cnt) << 10;
}

// ─── Picture ──────────────────────────────────────────────────────────────

static int src_w, src_h, margin;                    // margin: symbols each side
static int16_t vmap[V_ACTIVE];                      // source row per line, -1 black
static int16_t upto[V_ACTIVE];                      // highest row on lines 0..v, -1 none
static uint32_t rowbuf[NBUF][3][PIO_DVI_MAX_W];     // row y in buffer y % NBUF, per lane
static uint32_t pal_tmds[2][256][4];                // per colour lane 0 blue, 1 green, 2 red, unused
static volatile int pal_cur;
static volatile bool pal_pending;
static const uint8_t *(*volatile row_fn)(int y);
static void (*volatile frame_fn)(void);
static void (*volatile idle_fn)(void);

// mode, in RAM
static int h_front, h_sync, h_back;
static uint clk_pin;

// ─── Scan-out state ───────────────────────────────────────────────────────

typedef struct {
  const volatile void *read;
  volatile void *write;
  uint32_t count;
  uint32_t ctrl;
} block_t;
#define MAXBLK 12   // 11 at most, then the null block
static block_t lists[2][3][MAXBLK];
static uint data_ch[3], ctl_ch[3], sm_lane[3];
static uint32_t ctrl_word[3][2][2];          // lane, read increment, interrupt
static int list_sel, cur_n;                  // list being sent: lists[!list_sel], cur_n blocks
static uint32_t cur_v;                       // its line (0 = first visible)
static volatile uint32_t frame;
static volatile uint32_t restarts, missed, late_rows;
static volatile bool core1_ready;

// HDMI packets: three buffers (one sent, one queued, one being encoded),
// each tagged with the line it is for (frame * V_TOTAL + line).
static uint32_t island[3][3][ISLAND / 2];
static volatile uint32_t island_seq[3] = {~0u, ~0u, ~0u};
static int isl_slot;
static volatile uint32_t isl_want = ~0u;     // the line that has a packet coming
static volatile uint32_t prep_seq;
static volatile int prep_due, prep_slot;
static int prep_irq = -1, enc_irq = -1;

// Rows: the row interrupt encodes rows enc_next.. of frame enc_frame up to
// req_row of req_frame; done_row of done_frame is the last one finished.
static volatile uint32_t req_frame, done_frame = ~0u;
static volatile int req_row = -1, done_row = -1;
static uint32_t enc_frame = ~0u;
static int enc_next;
static volatile bool frame_req;
static volatile uint32_t enc_max_us, isr_max_us, busy_us;

static inline bool vsync_line(const uint32_t v) { return v >= V_SYNC0 && v < V_SYNC0 + V_SYNC; }
static inline uint32_t seq_of(const uint32_t f, const uint32_t v) { return f * V_TOTAL + v; }
static inline void pend_irq(const int irq) {
#if PICO_RP2040
  nvic_hw->ispr = 1u << irq;
#else
  nvic_hw->ispr[irq / 32] = 1u << (irq % 32);
#endif
}

// Line v's list for every lane, with island buffer isl (-1: none); returns
// the number of blocks before the null one (the same for every lane).
static int __not_in_flash_func(build)(block_t (*list)[MAXBLK], const uint32_t v, const int isl) {
  const bool vs = vsync_line(v), active = v < V_ACTIVE;
  const bool after_active = v > 0 && v - 1 < V_ACTIVE;   // its right margin comes first
  const uint32_t *pix = 0;
  if (active && vmap[v] >= 0) pix = rowbuf[vmap[v] & (NBUF - 1)][0];
  const int idle = vs ? W_VIDLE : W_IDLE, sync = vs ? W_VSYNC : W_HSYNC;
  int n = 0;
  for (int l = 0; l < 3; l++) {
    block_t *b = list[l];
    volatile void *fifo = &PIO_DVI->txf[sm_lane[l]];
    n = 0;
#define ADD(src, symbols, incr, irq) \
  (b[n].read = (src), b[n].write = fifo, b[n].count = (symbols) / 2, b[n].ctrl = ctrl_word[l][incr][irq], n++)
    if (after_active) ADD(&words[W_BLACK][l], margin, 0, 0);
    if (isl >= 0) {   // never on a vsync line
      ADD(&words[W_IDLE][l], h_front - PREAMBLE, 0, 0);
      ADD(&words[W_IPRE][l], PREAMBLE, 0, 0);
      ADD(island[isl][l], ISLAND, 1, 0);
      ADD(&words[W_HSYNC][l], h_sync - ISLAND, 0, !active);
    } else {
      ADD(&words[idle][l], h_front, 0, 0);
      ADD(&words[sync][l], h_sync, 0, !active);
    }
    if (active) {
      ADD(&words[W_IDLE][l], h_back - PREAMBLE - GUARD, 0, 0);
      ADD(&words[W_VPRE][l], PREAMBLE, 0, 0);
      ADD(&words[W_VGUARD][l], GUARD, 0, 0);
      ADD(&words[W_BLACK][l], margin, 0, 1);
      if (pix) ADD(pix + l * PIO_DVI_MAX_W, 2 * src_w, 1, 0);
      else ADD(&words[W_BLACK][l], 2 * src_w, 0, 0);
    } else {
      ADD(&words[idle][l], h_back + H_ACTIVE, 0, 0);
    }
#undef ADD
    b[n].read = 0, b[n].write = 0, b[n].count = 0, b[n].ctrl = 0;
  }
  return n;
}

// Line v of frame f: its packet (hdmi_due once per line, in order) into the
// next island buffer, by the packet interrupt.
static void __not_in_flash_func(ask_packet)(const uint32_t f, const uint32_t v) {
  const uint32_t pkt = v >= V_PKT0 ? v - V_PKT0 : v + V_TOTAL - V_PKT0;
  const int due = hdmi_due(pkt, !vsync_line(v));
  if (due < 0) return;
  isl_slot = isl_slot == 2 ? 0 : isl_slot + 1;
  island_seq[isl_slot] = ~0u;
  prep_seq = seq_of(f, v), prep_due = due, prep_slot = isl_slot;
  isl_want = seq_of(f, v);
  pend_irq(prep_irq);
}

// Line v of frame f was just queued: the jobs for the lines after it.
static void __not_in_flash_func(line_jobs)(const uint32_t f, const uint32_t v) {
  uint32_t v1 = v + 1, f1 = f;
  if (v1 == V_TOTAL) v1 = 0, f1++;
  ask_packet(f1, v1);
  // the rows up to the one LEAD lines ahead
  uint32_t t = v1 + LEAD, ft = f1;
  if (t >= V_TOTAL) t -= V_TOTAL, ft++;
  if (t < V_ACTIVE && upto[t] >= 0) {
    req_frame = ft, req_row = upto[t];
    pend_irq(enc_irq);
  } else if (v1 == V_ACTIVE + 2) {   // bottom border: the frame function
    frame_req = true;
    pend_irq(enc_irq);
  }
}

static void stream_start(void);

static void __not_in_flash_func(dma_irq)(void) {
  const uint32_t t0 = time_us_32();
  dma_hw->ints0 = 1u << data_ch[0];
  // every lane's control channel has loaded the line's last block (its
  // read address is then the null block), with time to spare
  block_t (*cur)[MAXBLK] = lists[!list_sel];
  for (int l = 0; l < 3; l++) {
    const uintptr_t stop = (uintptr_t) &cur[l][cur_n];
    int spin = 0;
    uintptr_t r;
    while ((r = dma_hw->ch[ctl_ch[l]].read_addr) != stop) {
      if (r > stop || ++spin > 2000) break;
    }
    if (r != stop || dma_hw->ch[data_ch[l]].transfer_count < 8) {
      restarts = restarts + 1;
      stream_start();
      return;
    }
  }
  // line cur_v's pixels start now: their row must be done
  const uint32_t c = cur_v;
  if (c < V_ACTIVE && vmap[c] >= 0 && (done_frame != frame || done_row < vmap[c]))
    late_rows = late_rows + 1;
  // the next line
  uint32_t v = cur_v + 1, f = frame;
  if (v == V_TOTAL) v = 0, f = frame = f + 1;
  const uint32_t seq = seq_of(f, v);
  int isl = -1;
  if (isl_want == seq) {
    for (int i = 0; i < 3; i++) if (island_seq[i] == seq) isl = i;
    if (isl < 0) missed = missed + 1;
  }
  block_t (*next)[MAXBLK] = lists[list_sel];
  const int n = build(next, v, isl);
  for (int l = 0; l < 3; l++) dma_hw->ch[ctl_ch[l]].read_addr = (uintptr_t) next[l];
  list_sel = !list_sel;
  cur_n = n;
  cur_v = v;
  line_jobs(f, v);
  const uint32_t dt = time_us_32() - t0;
  busy_us += dt;
  if (dt > isr_max_us) isr_max_us = dt;
}

// The packet interrupt: hdmi.c's 36 symbol words (lanes 0-2 in bits 0-9,
// 10-19, 20-29) as two symbols a word per lane.
static void __not_in_flash_func(packet_irq)(void) {
  const uint32_t t0 = time_us_32();
  const uint32_t seq = prep_seq;
  const int slot = prep_slot;
  uint32_t w[ISLAND];
  hdmi_island(prep_due, w);
  for (int l = 0; l < 3; l++) {
    uint32_t *o = island[slot][l];
    const int sh = 10 * l;
    for (int i = 0; i < ISLAND / 2; i++)
      o[i] = (w[2 * i] >> sh & 0x3ff) | (w[2 * i + 1] >> sh & 0x3ff) << 10;
  }
  __dmb();
  island_seq[slot] = seq;
  busy_us += time_us_32() - t0;
}

void pio_dvi_encode_row(const uint8_t *src, uint32_t *d0, const uint32_t *pal, int n);   // pio_dvi_enc.S

static void __not_in_flash_func(encode_row)(const int y) {
  const uint8_t *(*fill)(int) = row_fn;
  const uint8_t *src = fill ? fill(y) : 0;
  uint32_t *d0 = rowbuf[y & (NBUF - 1)][0], *d1 = d0 + PIO_DVI_MAX_W, *d2 = d1 + PIO_DVI_MAX_W;
  const int w = src_w;
  if (!src) {
    const uint32_t b0 = words[W_BLACK][0], b1 = words[W_BLACK][1], b2 = words[W_BLACK][2];
    for (int x = 0; x < w; x++) d0[x] = b0, d1[x] = b1, d2[x] = b2;
    return;
  }
  pio_dvi_encode_row(src, d0, pal_tmds[pal_cur][0], w);
}

// The row interrupt: the frame function (bottom border), or the rows asked for.
static void __not_in_flash_func(row_irq)(void) {
  const uint32_t t0 = time_us_32();
  if (frame_req) {
    frame_req = false;
    void (*fr)(void) = frame_fn;
    if (fr) fr();
    if (pal_pending) {
      pal_cur = !pal_cur;
      __dmb();
      pal_pending = false;
    }
  }
  const uint32_t f = req_frame;
  const int last = req_row;
  if (f != enc_frame) enc_frame = f, enc_next = 0;
  while (enc_next <= last) {
    encode_row(enc_next);
    __dmb();
    done_frame = f, done_row = enc_next;
    enc_next++;
  }
  const uint32_t dt = time_us_32() - t0;
  busy_us += dt;
  if (dt > enc_max_us) enc_max_us = dt;
}

// (Re)start at the top of a frame: lanes and clock stopped, DMA aborted,
// line 0 queued, the FIFOs filled, then all four lanes started together.
static void __not_in_flash_func(stream_start)(void) {
  uint32_t sm_mask = 0, ch_mask = 0;
  for (int l = 0; l < 3; l++) sm_mask |= 1u << sm_lane[l], ch_mask |= 1u << data_ch[l] | 1u << ctl_ch[l];
  hw_clear_bits(&PIO_DVI->ctrl, sm_mask << PIO_CTRL_SM_ENABLE_LSB);
  const uint slice = pwm_gpio_to_slice_num(clk_pin);
  pwm_set_enabled(slice, false);
  for (int l = 0; l < 3; l++) {   // enable off before the abort (RP2040-E13, RP2350-E5)
    hw_clear_bits(&dma_hw->ch[data_ch[l]].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
    hw_clear_bits(&dma_hw->ch[ctl_ch[l]].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
  }
  dma_hw->abort = ch_mask;
  for (int l = 0; l < 3; l++)
    while ((dma_hw->ch[data_ch[l]].ctrl_trig | dma_hw->ch[ctl_ch[l]].ctrl_trig) & DMA_CH0_CTRL_TRIG_BUSY_BITS) {}
  dma_hw->ints0 = ch_mask;
  for (int l = 0; l < 3; l++) {
    const uint sm = sm_lane[l];
    pio_sm_clear_fifos(PIO_DVI, sm);
    pio_sm_restart(PIO_DVI, sm);
    pio_sm_exec(PIO_DVI, sm, pio_encode_jmp(0));
  }
  pwm_set_counter(slice, 0);

  frame = frame + 1;
  cur_v = 0;
  list_sel = 0;
  cur_n = build(lists[0], 0, -1);
  list_sel = 1;
  for (int l = 0; l < 3; l++) {
    dma_channel_hw_t *c = &dma_hw->ch[ctl_ch[l]];
    c->read_addr = (uintptr_t) lists[0][l];
    c->write_addr = (uintptr_t) &dma_hw->ch[data_ch[l]].read_addr;
    c->transfer_count = 4;
    c->ctrl_trig = c->al1_ctrl | DMA_CH0_CTRL_TRIG_EN_BITS;   // loads block 0, which starts the lane
  }
  for (int l = 0; l < 3; l++)
    for (int spin = 0; !pio_sm_is_tx_fifo_full(PIO_DVI, sm_lane[l]) && spin < 10000; spin++) {}
  line_jobs(frame, 0);
  pwm_set_enabled(slice, true);
  pio_enable_sm_mask_in_sync(PIO_DVI, sm_mask);
}

// Core 1: the interrupts, then the idle function whenever they let it run.
static void __not_in_flash_func(core1_main)(void) {
  prep_irq = user_irq_claim_unused(true);
  irq_set_exclusive_handler((uint) prep_irq, packet_irq);
  irq_set_priority((uint) prep_irq, 0x40);
  irq_set_enabled((uint) prep_irq, true);
  enc_irq = user_irq_claim_unused(true);
  irq_set_exclusive_handler((uint) enc_irq, row_irq);
  irq_set_priority((uint) enc_irq, 0xc0);
  irq_set_enabled((uint) enc_irq, true);
  irq_set_exclusive_handler(DMA_IRQ_0, dma_irq);
  irq_set_priority(DMA_IRQ_0, 0);
  dma_hw->inte0 |= 1u << data_ch[0];
  stream_start();
  irq_set_enabled(DMA_IRQ_0, true);
  core1_ready = true;
  for (;;) {
    void (*idle)(void) = idle_fn;
    if (idle) idle();
    else __wfi();
  }
}

// ─── API (thread code, either core) ───────────────────────────────────────

static void encode_palette(int set, const uint8_t rgb[256][3]) {
  for (int i = 0; i < 256; i++)
    for (int l = 0; l < 3; l++) pal_tmds[set][i][l] = tmds_pair(rgb[i][2 - l]);
}

void pio_dvi_set_palette(const uint8_t rgb[256][3]) {
  while (pal_pending) tight_loop_contents();
  encode_palette(!pal_cur, rgb);
  __dmb();
  pal_pending = true;   // the row interrupt switches in the bottom border
}

void pio_dvi_set_colour(int i, uint8_t r, uint8_t g, uint8_t b) {
  while (pal_pending) tight_loop_contents();
  const uint8_t c[3] = {b, g, r};
  for (int l = 0; l < 3; l++) pal_tmds[0][i][l] = pal_tmds[1][i][l] = tmds_pair(c[l]);
}

void pio_dvi_set_rows(const uint8_t *(*row)(int y), void (*frame_cb)(void)) {
  frame_fn = frame_cb;
  row_fn = row;
}

void pio_dvi_set_idle(void (*idle)(void)) { idle_fn = idle; }

uint32_t pio_dvi_frame(void) { return frame; }

void pio_dvi_get_stats(pio_dvi_stats_t *s) {
  s->restarts = restarts;
  s->missed = missed;
  s->late_rows = late_rows;
  s->enc_max_us = enc_max_us;
  s->isr_max_us = isr_max_us;
  s->busy_us = busy_us;
  enc_max_us = isr_max_us = busy_us = 0;
}

void pio_dvi_set_clock(const pio_dvi_mode_t *mode) {
#if PICO_RP2040
  vreg_set_voltage(mode->sys_khz > 252000 ? VREG_VOLTAGE_1_30 : VREG_VOLTAGE_1_20);
#else
  if (mode->sys_khz >= 384000) {   // as PicoGameDos (1.30 V left an Olimex black)
    vreg_disable_voltage_limit();
    vreg_set_voltage(VREG_VOLTAGE_1_35);
  } else
    vreg_set_voltage(mode->sys_khz > 252000 ? VREG_VOLTAGE_1_30 : VREG_VOLTAGE_1_20);
#endif
  sleep_ms(10);
  set_sys_clock_khz(mode->sys_khz, true);
}

// The pads as PicoDVI sets them: 2 mA, slow edges, no input.
static void pad_setup(const uint gpio) {
  hw_write_masked(&pads_bank0_hw->io[gpio], 0,
                  PADS_BANK0_GPIO0_DRIVE_BITS | PADS_BANK0_GPIO0_SLEWFAST_BITS | PADS_BANK0_GPIO0_IE_BITS);
}

void pio_dvi_init(const pio_dvi_pins_t *pins, const pio_dvi_mode_t *mode,
                  int w, int h, const int16_t map[PIO_DVI_LINES]) {
  hard_assert(w > 0 && w <= PIO_DVI_MAX_W && !(w & 3));
  h_front = mode->h_front, h_sync = mode->h_sync, h_back = mode->h_back;
  src_w = w, src_h = h;
  margin = H_ACTIVE / 2 - w;   // symbols each side: 2w in the middle
  int top = -1;
  for (int v = 0; v < V_ACTIVE; v++) {
    vmap[v] = map[v];
    if (map[v] > top) top = map[v];
    upto[v] = (int16_t) top;
  }
  clk_pin = pins->clk;

  // symbols: lane 0 the syncs (active low), lanes 1 and 2 the preambles
  static const uint16_t sym[NWORDS - 1][3] = {
    [W_IDLE] = {CTRL_11, CTRL_00, CTRL_00},   [W_HSYNC] = {CTRL_10, CTRL_00, CTRL_00},
    [W_VIDLE] = {CTRL_01, CTRL_00, CTRL_00},  [W_VSYNC] = {CTRL_00, CTRL_00, CTRL_00},
    [W_VPRE] = {CTRL_11, CTRL_01, CTRL_00},   [W_IPRE] = {CTRL_11, CTRL_01, CTRL_01},
    [W_VGUARD] = {0x2cc, 0x133, 0x2cc},
  };
  for (int k = 0; k < NWORDS - 1; k++)
    for (int l = 0; l < 3; l++) words[k][l] = PAIR(sym[k][l]);
  for (int l = 0; l < 3; l++) words[W_BLACK][l] = tmds_pair(0);
  static const uint8_t grey[256][3];   // black until the first palette
  encode_palette(0, grey);
  for (int r = 0; r < NBUF; r++)
    for (int l = 0; l < 3; l++)
      for (int x = 0; x < PIO_DVI_MAX_W; x++) rowbuf[r][l][x] = words[W_BLACK][l];

  const uint lane_pin[3] = {pins->d0, pins->d1, pins->d2};
#if !PICO_RP2040
  if (pins->d0 >= 32 || pins->d1 >= 32 || pins->d2 >= 32) pio_set_gpio_base(PIO_DVI, 16);
#endif
  const uint offset = pio_add_program(PIO_DVI, &tmds_program);
  for (int l = 0; l < 3; l++) {
    sm_lane[l] = (uint) pio_claim_unused_sm(PIO_DVI, true);
    tmds_program_init(PIO_DVI, sm_lane[l], offset, lane_pin[l]);
    pad_setup(lane_pin[l]);
    pad_setup(lane_pin[l] + 1);
  }
  // the clock lane: a PWM slice, 10 system clocks a period, the pair in antiphase
  const uint slice = pwm_gpio_to_slice_num(clk_pin);
  pwm_config pc = pwm_get_default_config();
  pwm_config_set_output_polarity(&pc, true, false);
  pwm_config_set_wrap(&pc, 9);
  pwm_init(slice, &pc, false);
  pwm_set_both_levels(slice, 5, 5);
  gpio_set_function(clk_pin, GPIO_FUNC_PWM);
  gpio_set_function(clk_pin + 1, GPIO_FUNC_PWM);
  pad_setup(clk_pin);
  pad_setup(clk_pin + 1);

  // DMA: per lane a data channel (to the lane's FIFO, chained to its
  // control channel) and a control channel (four words into the data
  // channel's registers, the last one its trigger)
  for (int l = 0; l < 3; l++) {
    data_ch[l] = (uint) dma_claim_unused_channel(true);
    ctl_ch[l] = (uint) dma_claim_unused_channel(true);
  }
  for (int l = 0; l < 3; l++) {
    for (int incr = 0; incr < 2; incr++)
      for (int irq = 0; irq < 2; irq++) {
        dma_channel_config c = dma_channel_get_default_config(data_ch[l]);
        channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
        channel_config_set_read_increment(&c, incr);
        channel_config_set_write_increment(&c, false);
        channel_config_set_dreq(&c, pio_get_dreq(PIO_DVI, sm_lane[l], true));
        channel_config_set_chain_to(&c, ctl_ch[l]);
        channel_config_set_irq_quiet(&c, !(irq && l == 0));
        ctrl_word[l][incr][irq] = channel_config_get_ctrl_value(&c);
      }
    dma_channel_config c = dma_channel_get_default_config(ctl_ch[l]);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, true);
    channel_config_set_ring(&c, true, 4);   // 16 bytes: the data channel's four registers
    dma_channel_configure(ctl_ch[l], &c, &dma_hw->ch[data_ch[l]].read_addr, lists[0][l], 4, false);
  }
  bus_ctrl_hw->priority = BUSCTRL_BUS_PRIORITY_DMA_W_BITS | BUSCTRL_BUS_PRIORITY_DMA_R_BITS;
  hdmi_init(mode->sys_khz * 100u, (uint32_t) (h_front + h_sync + h_back + H_ACTIVE), mode->vic, mode->acr_n);
  multicore_launch_core1(core1_main);
  while (!core1_ready) tight_loop_contents();
}

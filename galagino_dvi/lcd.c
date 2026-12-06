/*
 * lcd.c - 640x480p60 DVI/HDMI over HSTX (GPIO 12-19), without a frame buffer
 *
 * From PicoGameDos' boards/dvi/lcd.c (same author, MIT), itself from
 * pico-scumm's backend/dvi/lcd.c and pico-snes' dvi/lcd.c, whose HSTX
 * set-up, TMDS control symbols and ping-pong DMA command lists follow
 * pico-examples' hstx/dvi_out_hstx_encoder (BSD-3-Clause). Changed for
 * Galagino: all 480 lines are separate (PicoGameDos sends 200 rows twice
 * each), the line source is a callback that writes finished words, pixels
 * are RGB555 (red on top, as pico_lib's encoder on the PiZero), and the
 * on-screen DVI_DIAG colours are gone (main.c shows the counters).
 *
 * Core 1 asks for each line (lcd_set_lines) just before it is sent and
 * writes it into a ring of NSLOT line buffers: the line's head (sync,
 * porches, the TMDS command for 640 pixels) and then 320 words of two
 * pixels each.
 *
 * Scan-out: two DMA channels chained ping-pong, each reloaded from an
 * interrupt on core 1 with the piece after next. A visible line is one
 * piece; a line with an HDMI packet is two pieces, the island list (which
 * ends with the head) and the pixels. A line whose buffer is not ready in
 * time is sent from what the buffer holds (a line from a few lines before).
 *
 * Lines are numbered g = frame * 480 + line across frames: a buffer may be
 * refilled once the line two after its old one has been queued (scan_g);
 * the interrupt sends a buffer only if its tag is recent.
 *
 * HSTX needs 126 MHz: clk_sys / 2 at 252 MHz, or, at a multiple of 48 MHz
 * (288, 384), USB and ADC from the system PLL and the USB PLL making
 * exactly 126 MHz for HSTX.
 *
 * HDMI audio (hdmi.c): lines that carry a packet get a command list built in
 * a lower-priority software interrupt on core 1.
 *
 * The interrupts and core 1's loop run from RAM: flash reads stall while
 * core 0 misses the XIP cache.
 */
#include "lcd.h"

#include <stdio.h>

#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/pll.h"
#include "hardware/resets.h"
#include "hardware/structs/bus_ctrl.h"
#include "hardware/structs/hstx_ctrl.h"
#include "hardware/structs/hstx_fifo.h"
#include "hardware/structs/nvic.h"
#include "hardware/sync.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"

#include "board.h"
#include "hdmi.h"

#define SYS_HZ (GALAGINO_SYS_CLK_MHZ * 1000000u)
#define HSTX_HZ 126000000u   // 25.2 MHz pixels x 10 bits / 2 bits per clock
#define USB_HZ 48000000u
#define HSTX_FROM_SYS (SYS_HZ % HSTX_HZ == 0 && (SYS_HZ / HSTX_HZ) % 2 == 0)
_Static_assert(HSTX_FROM_SYS || SYS_HZ % USB_HZ == 0,
               "clk_sys must be 126 MHz times an even number, or a multiple of 48 MHz");

// TMDS control symbols: lane 0 carries hsync (bit 0) and vsync (bit 1).
#define TMDS_CTRL_00 0x354u
#define TMDS_CTRL_01 0x0abu
#define TMDS_CTRL_10 0x154u
#define TMDS_CTRL_11 0x2abu
#define SYNC(c) ((c) | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20))
#define SYNC_V0_H0 SYNC(TMDS_CTRL_00)
#define SYNC_V0_H1 SYNC(TMDS_CTRL_01)
#define SYNC_V1_H0 SYNC(TMDS_CTRL_10)
#define SYNC_V1_H1 SYNC(TMDS_CTRL_11)

// 640x480p60, both syncs active low.
#define H_FRONT  16
#define H_SYNC   96
#define H_BACK   48
#define H_ACTIVE 640
#define V_FRONT  10
#define V_SYNC   2
#define V_BACK   33
#define V_ACTIVE LCD_LINES
#define V_BLANK  (V_FRONT + V_SYNC + V_BACK)
#define V_TOTAL  (V_BLANK + V_ACTIVE)
#define PIC_W    LCD_LINE_WORDS
_Static_assert(2 * PIC_W == H_ACTIVE, "two pixels a word fill the line");

#define HSTX_CMD_RAW        (0x0u << 12)
#define HSTX_CMD_RAW_REPEAT (0x1u << 12)
#define HSTX_CMD_TMDS       (0x2u << 12)
#define HSTX_CMD_NOP        (0xfu << 12)

#define HSYNC(v1, v0) \
    HSTX_CMD_RAW_REPEAT | H_FRONT, v1, HSTX_CMD_NOP, HSTX_CMD_RAW_REPEAT | H_SYNC, v0, HSTX_CMD_NOP
static uint32_t vblank_line[] = {HSYNC(SYNC_V1_H1, SYNC_V1_H0), HSTX_CMD_RAW_REPEAT | (H_BACK + H_ACTIVE),
                                 SYNC_V1_H1, HSTX_CMD_NOP};
static uint32_t vsync_line[] = {HSYNC(SYNC_V0_H1, SYNC_V0_H0), HSTX_CMD_RAW_REPEAT | (H_BACK + H_ACTIVE),
                                SYNC_V0_H1, HSTX_CMD_NOP};
// A visible line up to its pixels: ends with the TMDS command, so the next
// piece (the pixels) is its data. HDMI: the back porch ends with the video
// preamble (CTL0) and guard band.
#define PREAMBLE 8
#define VIDEO_PREAMBLE  (TMDS_CTRL_11 | TMDS_CTRL_01 << 10 | TMDS_CTRL_00 << 20)
#define ISLAND_PREAMBLE (TMDS_CTRL_11 | TMDS_CTRL_01 << 10 | TMDS_CTRL_01 << 20)   // CTL0, CTL2
#define VIDEO_GUARD     (0x2ccu | 0x133u << 10 | 0x2ccu << 20)
// DVI_HDMI_AUDIO=0 (-DDVI_HDMI_AUDIO=OFF): plain DVI, no packets and no sound.
#ifndef DVI_HDMI_AUDIO
#define DVI_HDMI_AUDIO 1
#endif
#if DVI_HDMI_AUDIO
#define HEAD_WORDS 14   // exactly: a word too many would be taken as pixels
static uint32_t __not_in_flash("dvi_head") active_head[HEAD_WORDS] = {HSYNC(SYNC_V1_H1, SYNC_V1_H0),
                                           HSTX_CMD_RAW_REPEAT | (H_BACK - PREAMBLE - 2), SYNC_V1_H1,
                                           HSTX_CMD_RAW_REPEAT | PREAMBLE, VIDEO_PREAMBLE,
                                           HSTX_CMD_RAW | 2, VIDEO_GUARD, VIDEO_GUARD,
                                           HSTX_CMD_TMDS | H_ACTIVE};
#else
#define HEAD_WORDS 9
static uint32_t __not_in_flash("dvi_head") active_head[HEAD_WORDS] = {HSYNC(SYNC_V1_H1, SYNC_V1_H0), HSTX_CMD_RAW_REPEAT | H_BACK,
                                           SYNC_V1_H1, HSTX_CMD_TMDS | H_ACTIVE};
#endif
#define HSYNC_WORDS 6   // active_head's front porch and sync
// active_head in RAM: island_line copies it in the packet interrupt, which
// must finish within the blanking after a line with a packet; a flash cache
// miss there left lines without their packet (PicoGameDos on the Olimex).

// A line with a data island (never a vsync line): front porch ending in the
// island preamble, the island at the start of the sync pulse, the rest of
// the pulse, then the back porch (blank line), or for a visible line
// active_head's rest, so that the line's pixels follow.
#define ISLAND_LIST_WORDS (7 + HDMI_ISLAND_WORDS + HEAD_WORDS - HSYNC_WORDS)
// Three in turn: one may still be sent, one is queued, one is built.
static uint32_t island_list[3][ISLAND_LIST_WORDS];
static uint32_t island_buf;
static const uint32_t *next_list;   // the coming line's list
static uint32_t next_len;

static uint32_t *__not_in_flash_func(island_line)(const int due, const bool active, uint32_t *len) {
    island_buf = island_buf == 2 ? 0 : island_buf + 1;
    uint32_t *w = island_list[island_buf], n = 0;
    hdmi_island(due, w + 5);
    w[n++] = HSTX_CMD_RAW_REPEAT | (H_FRONT - PREAMBLE);
    w[n++] = SYNC_V1_H1;
    w[n++] = HSTX_CMD_RAW_REPEAT | PREAMBLE;
    w[n++] = ISLAND_PREAMBLE;
    w[n++] = HSTX_CMD_RAW | HDMI_ISLAND_WORDS;
    n += HDMI_ISLAND_WORDS;
    w[n++] = HSTX_CMD_RAW_REPEAT | (H_SYNC - HDMI_ISLAND_WORDS);
    w[n++] = SYNC_V1_H0;
    if (active) {
        for (int i = HSYNC_WORDS; i < HEAD_WORDS; i++) w[n++] = active_head[i];
    } else {
        w[n++] = HSTX_CMD_RAW_REPEAT | (H_BACK + H_ACTIVE);
        w[n++] = SYNC_V1_H1;
        w[n++] = HSTX_CMD_NOP;
    }
    *len = n;
    return w;
}

static uint32_t line, part;   // scan-out position
static bool line_due_now;     // the line has a packet

// Whether line l carries a packet (hdmi_due, every line), and which.
static int __not_in_flash_func(line_due)(const uint32_t l) {
    return DVI_HDMI_AUDIO ? hdmi_due(l, !(l >= V_FRONT && l < V_FRONT + V_SYNC)) : -1;
}

// The software interrupt: builds prep_line's list, then marks it ready.
// Raised only for lines with a packet.
static volatile uint32_t prep_line, ready_line = ~0u;
static volatile int prep_due;
static int prep_irq = -1;

static void __not_in_flash_func(prepare_irq)(void) {
    const uint32_t l = prep_line;
    next_list = island_line(prep_due, l >= V_BLANK, &next_len);
    __dmb();
    ready_line = l;
}

// Line buffers (head, then pixels); core 1 may be up to NSLOT - 2 lines
// ahead. Lines without a source are black_line.
#define NSLOT 8   // 1.3 KB each, a power of two (g % NSLOT)
#define LINE_WORDS (HEAD_WORDS + PIC_W)
_Static_assert(V_ACTIVE % NSLOT == 0, "g % NSLOT must be the line's slot in every frame");
static uint32_t slots[NSLOT][LINE_WORDS];
static volatile uint32_t slot_tag[NSLOT];
static uint32_t black_line[LINE_WORDS];

static void (*volatile fill_fn)(int y, uint32_t *words);
static void (*volatile frame_fn)(void);

// Scan-out state (interrupt, core 1).
static uint ch_a, ch_b;
static uint32_t ctrl_list[2];   // per channel (its chain target)
static bool pong;
static volatile uint32_t frame;     // display frame being sent
static volatile uint32_t scan_g;    // last line whose pixels have been queued
static volatile uint32_t restarts, late_lines, missed;
static volatile bool core1_ready;

static uint32_t channel_ctrl(const uint ch, const uint chain, const enum dma_channel_transfer_size size,
                             const bool incr) {
    dma_channel_config c = dma_channel_get_default_config(ch);
    channel_config_set_chain_to(&c, chain);
    channel_config_set_dreq(&c, DREQ_HSTX);
    channel_config_set_transfer_data_size(&c, size);
    channel_config_set_read_increment(&c, incr);
    channel_config_set_write_increment(&c, false);
    return c.ctrl;
}

/* ------------------------------ scan-out (RAM) ----------------------------- */

static void __not_in_flash_func(hstx_setup)(void) {
    // RGB555, two pixels a word (low half first): blue (bits 4:0), green
    // (9:5) and red (14:10) rotated to bits 7:3 of lanes 0, 1, 2.
    hstx_ctrl_hw->expand_tmds = 4 << HSTX_CTRL_EXPAND_TMDS_L2_NBITS_LSB | 7 << HSTX_CTRL_EXPAND_TMDS_L2_ROT_LSB |
                                4 << HSTX_CTRL_EXPAND_TMDS_L1_NBITS_LSB | 2 << HSTX_CTRL_EXPAND_TMDS_L1_ROT_LSB |
                                4 << HSTX_CTRL_EXPAND_TMDS_L0_NBITS_LSB | 29 << HSTX_CTRL_EXPAND_TMDS_L0_ROT_LSB;
    hstx_ctrl_hw->expand_shift = 2 << HSTX_CTRL_EXPAND_SHIFT_ENC_N_SHIFTS_LSB |
                                 16 << HSTX_CTRL_EXPAND_SHIFT_ENC_SHIFT_LSB |
                                 1 << HSTX_CTRL_EXPAND_SHIFT_RAW_N_SHIFTS_LSB |
                                 0 << HSTX_CTRL_EXPAND_SHIFT_RAW_SHIFT_LSB;
    // HSTX bit n is GPIO 12+n; each pair is -,+ (the - pin inverted).
    hstx_ctrl_hw->bit[0] = HSTX_CTRL_BIT0_CLK_BITS | HSTX_CTRL_BIT0_INV_BITS;
    hstx_ctrl_hw->bit[1] = HSTX_CTRL_BIT0_CLK_BITS;
    for (uint lane = 0; lane < 3; lane++) {
        const uint32_t sel = (lane * 10) << HSTX_CTRL_BIT0_SEL_P_LSB | (lane * 10 + 1) << HSTX_CTRL_BIT0_SEL_N_LSB;
        const uint pair = HSTX_PAIR(lane);   // board.h
        hstx_ctrl_hw->bit[2 + 2 * pair] = sel | HSTX_CTRL_BIT0_INV_BITS;
        hstx_ctrl_hw->bit[3 + 2 * pair] = sel;
    }
    // 10 bits per symbol, 2 per clock: pop every 5 clocks, clock pin period 5.
    hstx_ctrl_hw->csr = HSTX_CTRL_CSR_EXPAND_EN_BITS | 5u << HSTX_CTRL_CSR_CLKDIV_LSB |
                        5u << HSTX_CTRL_CSR_N_SHIFTS_LSB | 2u << HSTX_CTRL_CSR_SHIFT_LSB | HSTX_CTRL_CSR_EN_BITS;
}

// Queue the next piece of the frame on channel i (0: ch_a, 1: ch_b).
static void __not_in_flash_func(post)(const int i) {
    dma_channel_hw_t *c = &dma_hw->ch[i ? ch_b : ch_a];
    const uint32_t l = line;
    const uint32_t *list = ready_line == l ? next_list : 0;
    if (!list && part == 0 && line_due_now) missed++;
    if (l < V_FRONT || (l >= V_FRONT + V_SYNC && l < V_BLANK)) {
        c->al1_ctrl = ctrl_list[i];
        if (list) {
            c->read_addr = (uintptr_t) list;
            c->transfer_count = next_len;
        } else {
            c->read_addr = (uintptr_t) vblank_line;
            c->transfer_count = count_of(vblank_line);
        }
    } else if (l < V_BLANK) {
        c->al1_ctrl = ctrl_list[i];
        c->read_addr = (uintptr_t) vsync_line;
        c->transfer_count = count_of(vsync_line);
    } else {
        c->al1_ctrl = ctrl_list[i];
        if (part == 0 && list) {   // the island list, ending with the head
            c->read_addr = (uintptr_t) list;
            c->transfer_count = next_len;
            part = 1;
            return;
        }
        // The pixels: the whole line, or after the island list just them.
        const uint32_t g = frame * V_ACTIVE + (l - V_BLANK);
        scan_g = g;
        const uint32_t tag = slot_tag[g % NSLOT];
        const uint32_t *row = black_line;
        if (tag != g) late_lines++;
        if (g - tag <= V_ACTIVE) row = slots[g % NSLOT];   // this line, or a near one
        if (part == 1) {
            c->read_addr = (uintptr_t) (row + HEAD_WORDS);
            c->transfer_count = PIC_W;
        } else {
            c->read_addr = (uintptr_t) row;
            c->transfer_count = LINE_WORDS;
        }
        part = 0;
    }
    if (++line == V_TOTAL) {
        line = 0;
        frame = frame + 1;
    }
    // The line's pieces are all queued: prepare the next one.
    ready_line = ~0u;
    const int due = line_due(line);
    line_due_now = due >= 0;
    if (due >= 0) {
        prep_line = line, prep_due = due;
        nvic_hw->ispr[prep_irq / 32] = 1u << (prep_irq % 32);
    }
}

// Start the stream at the top of a frame (also after it broke: an
// interrupt came too late).
static void __not_in_flash_func(stream_restart)(void) {
    const uint32_t mask = 1u << ch_a | 1u << ch_b;
    hw_clear_bits(&dma_hw->ch[ch_a].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);   // RP2350-E5: before the abort
    hw_clear_bits(&dma_hw->ch[ch_b].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
    dma_hw->abort = mask;
    while ((dma_hw->ch[ch_a].ctrl_trig | dma_hw->ch[ch_b].ctrl_trig) & DMA_CH0_CTRL_TRIG_BUSY_BITS) {}
    dma_hw->ints0 = mask;
    reset_unreset_block_num_wait_blocking(RESET_HSTX);   // drops what the FIFO held
    hstx_setup();
    line = part = 0;
    const int due = line_due(0);
    line_due_now = due >= 0;
    if (due >= 0) {
        next_list = island_line(due, false, &next_len);
        ready_line = 0;
    }
    pong = false;
    frame = frame + 1;
    scan_g = frame * V_ACTIVE - 1;
    for (int i = 0; i < 2; i++) {
        dma_hw->ch[i ? ch_b : ch_a].write_addr = (uintptr_t) &hstx_fifo_hw->fifo;
        post(i);
    }
    dma_hw->multi_channel_trigger = 1u << ch_a;
}

static void __not_in_flash_func(dma_irq)(void) {
    const int i = pong;   // the channel that finished, to be reloaded
    const uint ch = i ? ch_b : ch_a, other = i ? ch_a : ch_b;
    dma_hw->ints0 = 1u << ch;
    // Running again, or the other one finished too: this reload comes too
    // late and the chain has replayed stale pieces.
    if ((dma_hw->ch[ch].ctrl_trig & DMA_CH0_CTRL_TRIG_BUSY_BITS) || (dma_hw->ints0 & 1u << other)) {
        restarts = restarts + 1;
        stream_restart();
        return;
    }
    pong = !pong;
    post(i);
}

// Core 1: the interrupts, then each line's buffer filled as soon as the
// line NSLOT - 2 before it has been queued.
static void __not_in_flash_func(core1_main)(void) {
    prep_irq = user_irq_claim_unused(true);
    irq_set_exclusive_handler((uint) prep_irq, prepare_irq);
    irq_set_priority((uint) prep_irq, PICO_LOWEST_IRQ_PRIORITY);
    irq_set_enabled((uint) prep_irq, true);
    irq_set_exclusive_handler(DMA_IRQ_0, dma_irq);
    irq_set_priority(DMA_IRQ_0, 0);
    dma_hw->inte0 |= 1u << ch_a | 1u << ch_b;
    stream_restart();
    irq_set_enabled(DMA_IRQ_0, true);
    core1_ready = true;

    uint32_t g = scan_g + 1;
    for (;;) {
        if ((int32_t) (scan_g - g) >= 0) g = scan_g + 1;               // fell behind
        while ((int32_t) (scan_g - (g - NSLOT + 2)) < 0) {}            // its buffer may still be read
        if ((int32_t) (scan_g - g) >= 0) continue;                     // and now too late
        uint32_t *s = slots[g % NSLOT] + HEAD_WORDS;
        const int y = (int) (g % V_ACTIVE);
        if (y == 0 && frame_fn) frame_fn();
        void (*fill)(int, uint32_t *) = fill_fn;
        if (fill) fill(y, s);
        else for (int x = 0; x < PIC_W; x++) s[x] = 0;
        __dmb();
        slot_tag[g % NSLOT] = g;
        g++;
    }
}

/* --------------------------------- core 0 ---------------------------------- */

void lcd_set_lines(void (*fill)(int y, uint32_t *words), void (*frame_cb)(void)) {
    frame_fn = frame_cb;
    fill_fn = fill;
}

uint32_t lcd_frame(void) { return frame; }
uint32_t lcd_restarts(void) { return restarts; }
uint32_t lcd_late_lines(void) { return late_lines; }
uint32_t lcd_missed_packets(void) { return missed; }

void lcd_init(void) {
    if (HSTX_FROM_SYS) {
        clock_configure_int_divider(clk_hstx, 0, CLOCKS_CLK_HSTX_CTRL_AUXSRC_VALUE_CLK_SYS, SYS_HZ, SYS_HZ / HSTX_HZ);
    } else {
        // Before USB starts: USB and ADC off the USB PLL first.
        clock_configure_int_divider(clk_usb, 0, CLOCKS_CLK_USB_CTRL_AUXSRC_VALUE_CLKSRC_PLL_SYS, SYS_HZ,
                                    SYS_HZ / USB_HZ);
        clock_configure_int_divider(clk_adc, 0, CLOCKS_CLK_ADC_CTRL_AUXSRC_VALUE_CLKSRC_PLL_SYS, SYS_HZ,
                                    SYS_HZ / USB_HZ);
        pll_deinit(pll_usb);
        pll_init(pll_usb, 1, 756000000, 6, 1);   // 12 MHz x 63 / 6 = 126 MHz
        clock_configure_undivided(clk_hstx, 0, CLOCKS_CLK_HSTX_CTRL_AUXSRC_VALUE_CLKSRC_PLL_USB, HSTX_HZ);
    }
    // Fast edges and full drive: the defaults are too soft for 252 Mbit/s
    // through the series resistors.
    for (int i = HSTX_FIRST_PIN; i < HSTX_FIRST_PIN + 8; i++) {
        gpio_set_function(i, GPIO_FUNC_HSTX);
        gpio_set_slew_rate(i, GPIO_SLEW_RATE_FAST);
        gpio_set_drive_strength(i, GPIO_DRIVE_STRENGTH_12MA);
    }
    for (int i = 0; i < NSLOT; i++) {
        slot_tag[i] = ~0u;
        for (int k = 0; k < HEAD_WORDS; k++) slots[i][k] = active_head[k];
    }
    for (int k = 0; k < HEAD_WORDS; k++) black_line[k] = active_head[k];
    ch_a = dma_claim_unused_channel(true);
    ch_b = dma_claim_unused_channel(true);
    for (int i = 0; i < 2; i++) {
        const uint ch = i ? ch_b : ch_a, chain = i ? ch_a : ch_b;
        ctrl_list[i] = channel_ctrl(ch, chain, DMA_SIZE_32, true);
    }
    bus_ctrl_hw->priority = BUSCTRL_BUS_PRIORITY_DMA_W_BITS | BUSCTRL_BUS_PRIORITY_DMA_R_BITS;
    hdmi_init();
    multicore_launch_core1(core1_main);
    while (!core1_ready) tight_loop_contents();
}

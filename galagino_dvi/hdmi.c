/*
 * hdmi.c - HDMI audio for the HSTX DVI boards: mono samples at 44.1 kHz as
 * HDMI audio sample packets (stereo, the same sample on both channels) in
 * the blanking of lcd.c's 640x480 stream.
 *
 * From PicoGameDos' boards/dvi/hdmi.c (same author, MIT), itself from
 * pico-scumm and pico-snes' dvi/hdmi.c, whose data islands follow the HDMI
 * 1.3a specification (TERC4, BCH ECC, packets), CEA-861-D (InfoFrames) and
 * IEC 60958 (channel status). Changed for Galagino: the ring holds samples
 * at the output rate (PicoGameDos sends each 22,050 Hz sample twice), and
 * it is bigger, as core 0 fills it once per frame; no PC speaker tone.
 *
 * Core 0 fills the ring; the scan-out interrupt asks hdmi_due which packet
 * a line carries: 4 samples every 126000 / 44100 lines (silence when the
 * ring runs dry), the AVI InfoFrame on line 0, the Audio InfoFrame on line
 * 1, Audio Clock Regeneration on every 32nd line (N 6272, CTS 28000: exact
 * for 44.1 kHz at the 25.2 MHz pixel clock). Its low-priority interrupt
 * (core 1) then encodes the packet straight into the line's command list
 * (hdmi_island).
 *
 * What runs on core 1 runs from RAM.
 */
#include "hdmi.h"

#include "hardware/sync.h"

// core 0 tops the ring up once per 60 Hz frame (735 samples)
#define RING        2048                 // samples (46 ms), a power of two
// the video mode: pixel clock, pixels per line, CEA-861 VIC (1: 640x480p60)
#define HDMI_PIX_HZ  25200000u
#define HDMI_H_TOTAL 800u
#define HDMI_VIC     1
#define RATE        HDMI_AUDIO_RATE
#define HDMI_ACR_N  6272                 // audio clock regeneration: CTS = pixel clock * N / (128 * RATE)
#define LINE_STEP   (RATE * HDMI_H_TOTAL)   // per line, against
#define PACKET_DUE  (4u * HDMI_PIX_HZ)      // 4 samples: RATE * 4 / line rate

// terc4, spread and the audio header in RAM: the packet interrupt reads no flash (lcd.c active_head)
static const uint16_t __not_in_flash("hdmi_tab") terc4[16] = {0x29c, 0x263, 0x2e4, 0x2e2, 0x171, 0x11e, 0x18e, 0x13c,
                                   0x2cc, 0x139, 0x19c, 0x2c6, 0x28e, 0x271, 0x163, 0x2c3};
#define GUARD_DATA 0x133u
#define WORD(l0, l1, l2) ((uint32_t) (l0) | (uint32_t) (l1) << 10 | (uint32_t) (l2) << 20)

static uint8_t bch_tab[256];   // BCH ECC (x^8 + x^7 + x^6 + 1) of a byte from a state

static uint8_t __not_in_flash_func(bch)(const uint8_t *b, const int n) {
    uint8_t e = 0;
    for (int i = 0; i < n; i++) e = bch_tab[b[i] ^ e];
    return e;
}

// A packet's 36 symbol words for a line outside vsync, the island inside
// the hsync pulse: lane 0 sends hsync 0, vsync 1, the header bit, and bit 3
// set after the first pixel; lanes 1 and 2 the subpackets' even and odd bits
// (symbol i: bits 2i and 2i + 1 of each, subpacket k as bit k of the nibble).
// spread[] moves a nibble's bits to two symbols at once: bits 0 and 1 to
// the first's lanes 1 and 2 (bits 0 and 4 of its byte), bits 2 and 3 to the
// second's.
static const uint16_t __not_in_flash("hdmi_tab") spread[16] = {
#define S(v) (uint16_t) (((v) & 1) | ((v) >> 1 & 1) << 4 | ((v) >> 2 & 1) << 8 | ((v) >> 3 & 1) << 12)
    S(0), S(1), S(2), S(3), S(4), S(5), S(6), S(7), S(8), S(9), S(10), S(11), S(12), S(13), S(14), S(15),
#undef S
};

static inline uint32_t spread8(const uint32_t b) {
    return spread[b & 15] | (uint32_t) spread[b >> 4] << 16;
}

static void __not_in_flash_func(encode)(const uint8_t hb[3], const uint8_t sb[4][7], uint32_t *out) {
    const uint32_t hdr = hb[0] | hb[1] << 8 | hb[2] << 16 | (uint32_t) bch(hb, 3) << 24;
    uint8_t ecc[4];
    for (int k = 0; k < 4; k++) ecc[k] = bch(sb[k], 7);
    const uint32_t guard = WORD(terc4[0xe], GUARD_DATA, GUARD_DATA);
    out[0] = out[1] = out[34] = out[35] = guard;
    uint32_t *o = out + 2;
    const uint32_t l0 = terc4[0xa], l0_flip = l0 ^ terc4[0xe];   // lane 0: header bit 0 or 1
    for (int m = 0; m < 8; m++) {   // byte m of each subpacket: symbols 4m to 4m + 3
        uint32_t x = m < 7 ? spread8(sb[0][m]) | spread8(sb[1][m]) << 1 | spread8(sb[2][m]) << 2 |
                                 spread8(sb[3][m]) << 3
                           : spread8(ecc[0]) | spread8(ecc[1]) << 1 | spread8(ecc[2]) << 2 | spread8(ecc[3]) << 3;
        uint32_t h = hdr >> 4 * m;
        for (int j = 0; j < 4; j++, x >>= 8, h >>= 1)
            *o++ = WORD(l0 ^ (l0_flip & -(h & 1)), terc4[x & 15], terc4[x >> 4 & 15]);
    }
    out[2] = (out[2] & ~0x3ffu) | terc4[2 | (hdr & 1) << 2];   // the first symbol: bit 3 clear
}

// The fixed packets: AVI InfoFrame, Audio InfoFrame, Audio Clock
// Regeneration, encoded once (pico-snes encoded the InfoFrames when sent,
// to save RAM; a copy is quicker, and a list not ready in time leaves its
// line without the packet).
enum { AVI_IF, AUDIO_IF, ACR, NFIXED };
static uint8_t fixed_hb[NFIXED][3], fixed_sb[NFIXED][4][7];
static uint32_t fixed_words[NFIXED][HDMI_ISLAND_WORDS];

static void infoframe(const int k, const uint8_t type, const uint8_t version, const uint8_t *body, const int len) {
    uint8_t *hb = fixed_hb[k], (*sb)[7] = fixed_sb[k];
    hb[0] = type, hb[1] = version, hb[2] = (uint8_t) len;
    uint8_t sum = (uint8_t) (type + version + len);
    for (int i = 0; i < len; i++) sb[(i + 1) / 7][(i + 1) % 7] = body[i], sum += body[i];
    sb[0][0] = (uint8_t) -sum;
}

/* ----------------------- samples: ring (core 0 -> core 1) ----------------------- */

static int16_t ring[RING];
static volatile uint32_t head, tail;
volatile uint32_t hdmi_audio_dry;   // output samples the ring had none for
static uint32_t line_acc;    // interrupt: LINE_STEP per line against PACKET_DUE
static int iec_frame;        // IEC 60958 frame in its 192-frame block

static inline uint32_t parity16(uint32_t v) {   // not libgcc's call
    v ^= v >> 8;
    v ^= v >> 4;
    return 0x6996u >> (v & 15) & 1;
}

// Four output samples from the ring. Channel status is all zero
// (consumer, linear PCM, 44.1 kHz).
static void __not_in_flash_func(encode_audio)(uint32_t *out) {
    uint8_t hb[3], sb[4][7];
    hb[0] = 0x02, hb[1] = 0x0f, hb[2] = 0;   // set here: an initialiser came from flash
    const uint32_t t = tail;
    const bool have = head - t >= 4;
#pragma GCC unroll 1
    for (int k = 0; k < 4; k++) {
        const uint32_t v = (uint16_t) (have ? ring[(t + k) & (RING - 1)] : 0);
        if (iec_frame == 0) hb[2] |= (uint8_t) (0x10 << k);   // block start (B.k)
        if (++iec_frame == 192) iec_frame = 0;
        uint8_t *b = sb[k];
        const uint8_t par = (uint8_t) parity16(v);   // even over sample, V, U, C
        b[0] = 0, b[1] = (uint8_t) v, b[2] = (uint8_t) (v >> 8);   // 24-bit, left-aligned
        b[3] = 0, b[4] = (uint8_t) v, b[5] = (uint8_t) (v >> 8);
        b[6] = (uint8_t) (par << 3 | par << 7);
    }
    if (have) {
        __dmb();
        tail = t + 4;
    } else {
        hdmi_audio_dry += 4;
    }
    encode(hb, sb, out);
}

// An audio packet never follows a line with a packet: it is encoded in the
// interrupt (up to ~1,900 cycles), and after a line with a packet the
// scan-out leaves it only that line's blanking (~6 us, less the HSTX FIFO),
// which ~1% missed in PicoGameDos (the TV lost 4 samples). A line later it
// has a whole line; the rate stays exact (line_acc).
static bool last_had;   // the previous line carried a packet

int __not_in_flash_func(hdmi_due)(const uint32_t line, const bool send) {
    line_acc += LINE_STEP;
    const bool after = last_had;
    last_had = false;
    if (!send) return -1;
    const int k = line == 0 ? AVI_IF : line == 1 ? AUDIO_IF : line % 32 == 2 ? ACR : -1;
    if (k >= 0) { last_had = true; return k; }
    if (line_acc < PACKET_DUE || after) return -1;
    line_acc -= PACKET_DUE;
    last_had = true;
    return NFIXED;   // audio
}

void __not_in_flash_func(hdmi_island)(const int due, uint32_t *out) {
    if (due < NFIXED) {
        for (int i = 0; i < HDMI_ISLAND_WORDS; i++) out[i] = fixed_words[due][i];
    } else {
        encode_audio(out);
    }
}

void hdmi_init(void) {
    for (int v = 0; v < 256; v++) {
        uint8_t e = 0;
        for (int k = 0; k < 8; k++) e = (uint8_t) ((e >> 1) ^ (((e ^ (v >> k)) & 1) ? 0x83 : 0));
        bch_tab[v] = e;
    }
    // AVI: RGB, 4:3, same aspect, full range, the mode's VIC (1: 640x480p60).
    static const uint8_t avi[13] = {0x00, 0x18, 0x08, HDMI_VIC};
    infoframe(AVI_IF, 0x82, 2, avi, 13);
    // Audio: IEC 60958 PCM, 2 channels, 16 bits, 44.1 kHz, FL/FR.
    static const uint8_t audio[10] = {0x11, 2 << 2 | 1};
    infoframe(AUDIO_IF, 0x84, 1, audio, 10);
    // Audio Clock Regeneration: 128 * 44100 = pixel clock * N / CTS (25.2
    // MHz: 28000; exact for the PiZero's 31.5 and 36 MHz too).
    const uint32_t n = HDMI_ACR_N, cts = (uint32_t) ((uint64_t) HDMI_PIX_HZ * HDMI_ACR_N / (128 * RATE));
    _Static_assert((uint64_t) HDMI_PIX_HZ * HDMI_ACR_N % (128 * RATE) == 0, "CTS must be exact");
    fixed_hb[ACR][0] = 0x01;
    for (int k = 0; k < 4; k++) {
        uint8_t *b = fixed_sb[ACR][k];
        b[0] = 0, b[1] = (uint8_t) (cts >> 16), b[2] = (uint8_t) (cts >> 8), b[3] = (uint8_t) cts;
        b[4] = (uint8_t) (n >> 16), b[5] = (uint8_t) (n >> 8), b[6] = (uint8_t) n;
    }
    for (int k = 0; k < NFIXED; k++) encode(fixed_hb[k], fixed_sb[k], fixed_words[k]);
}

/* ------------------------------ core 0's side ------------------------------ */

uint32_t hdmi_audio_space(void) {
    return RING - 1 - (head - tail);
}

void hdmi_audio_write(const int16_t *samples, uint32_t n) {
    const uint32_t space = hdmi_audio_space();
    if (n > space) n = space;
    const uint32_t h = head;
    for (uint32_t i = 0; i < n; i++) ring[(h + i) & (RING - 1)] = samples[i];
    __dmb();   // the samples land before the interrupt sees them
    head = h + n;
}

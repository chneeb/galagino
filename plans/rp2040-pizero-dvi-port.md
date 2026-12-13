# Galagino → Waveshare RP2040-PiZero (DVI) Port Plan

**Target board:** Waveshare RP2040-PiZero (RP2040, 264 KB SRAM, 16 MB flash, HDMI/DVI connector)
**Video/audio library:** ~~`pico_lib/dvi`~~ a new PIO driver after PicoGameDos' `boards/pizero/lcd.c` (see the reassessment)
**SDK:** `~/Source/pico-sdk`
**Status (2026-12-13):** restarted on branch `rp2040-pizero`; the PIO DVI driver works at 252–384 MHz, all six games run at 60 Hz, Pac-Man verified on hardware. The original verdict below (sections 0–11,
"Pac-Man only") is superseded by the reassessment and benchmark that follow; its RAM, audio and
build notes still apply where they don't conflict.

---

## Reassessment (2026-12-13)

Two of the three reasons for "Pac-Man only" were wrong:

1. **"Sysclk is locked to 252 MHz."** Only the *standard* 640×480p60 needs it. PIO DVI needs
   clk_sys = 10× the pixel clock, and the pixel clock may rise if the extra pixels go into the
   horizontal blanking at an unchanged line rate. PicoGameDos runs the RP2350-PiZero at 384 MHz this
   way (1220 pixels a line, porches 192/146/242, 59.95 Hz, VIC 0). The same works on the RP2040:
   315 MHz (1000 a line) or 360 MHz (1144 a line), as PicoGameDos' `board.h` lists. Some TVs may
   refuse a non-standard pixel clock; keep 252 as a build option.
2. **"Core 1 is fully consumed by TMDS encoding."** pico_lib's interpolator encoder used 35% of a
   core on the RP2350 with line doubling. PicoGameDos' driver encodes far less: DMA block lists
   send porches, syncs and black margins as one repeated word each (no buffers), each source row
   is encoded once even when shown on two lines, and a horizontally doubled pixel is a pair of
   TMDS symbols from a per-lane table (even then odd value, DC balanced). Estimate ~15–20% of
   core 1 for WIDE (448×432).
3. **"Core 0 is too slow"** was the open question. Measured below: it isn't.

### Benchmark (`galagino_rp2040_bench/`)

Headless firmware: each machine at each clock in its own boot (results kept across watchdog
reboots), attract mode, no input, 30 s warm-up, then 1200 frames. Everything runs from flash
(clk_sys/4); nothing copied to SRAM. One generic RP2040; it ran 360 MHz at 1.30 V.
Times in ms per frame, average / maximum. 60 Hz = 16.7 ms.

| Machine | emu @252 | emu @315 | emu @360 | draw @360 | conv @360 | snd @360 |
|---|---|---|---|---|---|---|
| Pac-Man | 4.4 / 4.7 | 3.6 / 3.7 | 3.1 / 3.3 | 2.7 / 2.8 | 4.1 | 0.1 |
| Galaga | 11.0 / 11.6 | 8.8 / 9.2 | 7.7 / 8.1 | 1.0 / 1.2 | 4.1 | 0.1 |
| Donkey Kong | 6.3 / 7.7 | 5.0 / 6.1 | 4.4 / 5.4 | 1.2 / 2.0 | 4.1 | 0.1 |
| Frogger | 4.1 / 4.2 | 3.3 / 3.4 | 2.8 / 2.9 | 2.3 / 2.3 | 4.1 | 0.2 |
| Digdug | 11.1 / 12.2 | 8.9 / 9.8 | 7.8 / 8.5 | 5.1 / 6.1 | 4.1 | 0.1 |
| 1942 | 4.6 / 5.7 | 3.7 / 4.5 | 3.2 / 4.0 | 2.9 / 3.2 | 4.1 | 0.4 |

`draw` = `core_prepare_frame()` + 36 rows; `conv` = naive C RGB565 → 8-bit through a 4 KB RGB444
table, whole frame (5.9 ms at 252, 4.7 at 315). Compared with the RP2350 the M0+ is ~1.0–1.6×
slower on the emulation (Digdug 11.1 vs 7.7 ms, Pac-Man 4.4 vs 2.7 at 252), not the 2× assumed.
DK and 1942 flag `game_started` on their first frame, hence the warm-up.

### Design

- **Core 0:** emulation only. Worst frame 12.2 ms at 252 MHz: fits 60 Hz at any of the clocks.
- **Core 1:** tile-row drawing (as the ESP32's video task, while core 0 emulates the next frame),
  colour conversion, and the scan-out interrupts. Digdug at 360: draw 5.1 + conv 4.1 + encode
  ~2–3 ≈ 12 ms, fits; at 252 it doesn't (→ 30 Hz video for Digdug).
- **Pixels:** 8 bits per pixel, lossless for all six games (palettes are 3-3-2 or a 256-entry
  4-4-4 PROM; a per-game RGB444 → index table keeps every colour distinct). Two 224×288 buffers =
  129 KB. Alternative that saves the RAM and the conversion pass: encode straight from a small
  ring of RGB565 tile rows with per-channel pair tables (32/64/32 entries), rows rendered just
  in time.
- **Layouts:** WIDE (448×432) and DOUBLE (374×480) have doubled pixels and work with table
  encoding; ASPECT (1.5× horizontally) would need real per-pixel TMDS encoding: dropped.
- **Driver:** port of PicoGameDos' `boards/pizero/lcd.c` + `tmds.pio` + `boards/dvi/hdmi.c`: 3 PIO0
  state machines, clock lane from PWM, everything core 1 touches in RAM. Written chip-neutral in
  `galagino_pico_common/` so the RP2350-PiZero could move to it later (not planned now).
- **Input:** native USB port as TinyUSB host (own 48 MHz PLL; independent of clk_sys), plus the
  I2C NES pad. VBUS on the RP2040-PiZero's native port untested.
- **Next steps:** ~~(1) the driver alone with a test picture and HDMI audio~~ done;
  ~~(2) Pac-Man end to end~~ done, and all six at 60 Hz (see below); next: test the other five
  on hardware, the slow menu, layouts.

### Driver bring-up (2026-12-13, `galagino_rp2040_pizero/dvitest`)

`galagino_pico_common/pio_dvi/` (`pio_dvi.c`, `pio_dvi_enc.S`, `hdmi.c`, `tmds.pio`) on the
RP2040-PiZero (D0 26, D1 24, D2 22, CLK 28, as uf2loader's `boards/pizero.h`). dvitest shows a
224×288 8-bit test picture in WIDE (448×432, every source row on 1 or 2 lines) plus a 440 Hz tone
as HDMI audio at 44.1 kHz; core 0 draws the next frame into a second buffer. **All four clocks
show a correct picture with sound on the user's HDMI monitor.** No late rows, missed audio
packets, stream restarts or audio underruns at any clock.

| clk_sys | pixel clock, line | fps | core 1 busy | row IRQ max |
|---|---|---|---|---|
| 252 MHz, 1.20 V | 25.2 MHz, 800 (VIC 1) | 60.00 | 65% | 29 µs |
| 315 MHz, 1.30 V | 31.5 MHz, 1000 | 60.00 | 49% | 14 µs |
| 360 MHz, 1.30 V | 36.0 MHz, 1144 | 59.94 | 43% | 13 µs |
| 384 MHz, 1.30 V | 38.4 MHz, 1220 | 59.95 | 40% | 12 µs |

At 252 the 2 s budget splits into DMA line IRQ ~16% (5.2 µs a line), packet IRQ ~16% and row
encoding ~33% (19 µs a row). The row encoder is Thumb-1 asm (`ldm` of a 16-byte entry holding the
three lanes' TMDS pairs): GCC's C loop took ~44 µs a row and overloaded core 1. The estimated
15–20% was for the RP2350 and assumed cheaper IRQs. At 360 that leaves ~57% of core 1 (~9.5 ms a
frame) for drawing plus conversion. Digdug needs ~9–10 ms, so it's tight. The DMA line IRQ and
packet IRQ are the next things to optimize if needed (e.g. precomputed block lists).
dvitest is built once per power-on mode (`dvitest`, `dvitest_315`, `_360`, `_384`); console keys
1–4 switch until the next power cycle.

### The game (2026-12-13, `galagino_rp2040_pizero/main.c`)

Core 0 emulates, renders the sound and serves USB; core 1 runs the scan-out interrupts and, in
the driver's idle function, draws the latest emulated frame (sprites, 36 tile rows in RGB565,
each converted to 8-bit indices) into one of two frame buffers while core 0 emulates the next.
A late frame is shown a frame later. Colours: a 32 KB table indexed by the RGB565 pixel without
blue's lowest bit (all game colours stay distinct); a game's colours get palette indices as they
first appear (`pio_dvi_set_colour`); the menu uses RGB332. The conversion is Thumb-1 asm
(`convert.S`, ~13 cycles a pixel): GCC's C took 11.6 ms a frame and Pac-Man only made 30 Hz.

**Hardware (2026-12-13): Pac-Man works on the user's monitor with sound and a USB gamepad on the
native USB-C port** (so the port powers VBUS). Attract mode at 360 MHz, all six at 60 Hz with 0
late rows / missed packets / audio underruns (console build, ms, avg / max; draw includes the
43% of core 1 the interrupts take):

| Machine | emu | draw | colours |
|---|---|---|---|
| Pac-Man | 3.3 / 3.6 | 10.5 / 11.3 | 11 |
| Galaga | 8.6 / 9.3 | 6.8 / 7.6 | 73 |
| Donkey Kong | 6.2 / 7.2 | 5.9 / 6.1 | 15 |
| Frogger | 3.0 / 3.2 | 9.2 / 9.6 | 8 |
| Digdug | 8.0 / 8.2 | 14.1 / 14.5 | 19 |
| 1942 | 3.4 / 4.2 | 11.5 / 12.9 | 38 |

The menu draws at only ~23 Hz: `render_logo()` (shared `galagino_core.c`) walks each RLE logo
from its start for every tile row. Builds: `galagino_rp2040_pizero` (USB host input, console on
UART0 GP0/GP1) and `galagino_rp2040_pizero_console` (console on USB, keys w/a/s/d, space, 1, 5,
x from it, for testing without a pad).

**Pads (2026-12-13, `galagino_pico_common/pads/`):** besides USB, up to two original NES/SNES pads
read by PIO1 (`nes_pad.pio`; pins as pico-infonesPlus: clock/latch/data GP5/9/6 and GP10/11/12,
powered from 5 V as there; a series resistor on data is advisable, the RP2040 isn't 5 V tolerant) and a NES Mini pad on I2C1 GP2/GP3 (copy
of `galagino_pizero/pad.c`). All feed player 1 (the games are one-player in Galagino: no START2).
**The user's NES pad works (2026-12-13, at 5 V as in pico-infonesPlus)** once each bit is
sampled while the clock is low, 4 us after the falling edge, as infonesPlus' `nespad` does: it
drives the data line only then (sampling while the clock was high gave A alone). It sends 1s,
not 0s, after its 8 buttons. The console line shows the raw readings.
---

## 0. Verdict first

**Pac-Man: yes. The other five games: probably not at full speed on RP2040.**

This is a hard-constraints conclusion, not pessimism, and it comes from three facts that stack:

1. **Sysclk is locked to 252 MHz.** In `pico_lib/dvi`, `getTiming640x480p60Hz()` sets
   `bitClockKHz = clock_get_hz(clk_sys)/1000`, and TMDS needs 10× the pixel clock. 640×480p60
   ⇒ 25.2 MHz pixel ⇒ **252 MHz system clock, non-negotiable**. There is no overclocking
   headroom to spend on emulation — turning the clock up changes the video timing.
   (You can push ~264 MHz and let the monitor tolerate a 26.4 MHz pixel clock, but that's ~5%.)

2. **Core 1 is fully consumed by TMDS encoding.** On RP2040 there is no HSTX; `core1_main()`
   in `pico_shared/FrensHelpers.cpp:1030` spins in `convertScanBuffer12bpp()` forever. Core 1
   is not available for emulation.

3. **So core 0 must do everything ESP32 currently splits across two cores** — Z80 emulation
   *and* tile/sprite rendering *and* audio generation — on a Cortex-M0+, which is roughly
   0.7× the ESP32 LX6's per-clock throughput on interpreter-style code (table dispatch, byte
   loads, dense branching — M0+'s weakest profile).

Net: core 0 has about **0.7× of one ESP32 core** to do the work that today needs **two** ESP32
cores. Call it a ~2.5–3× shortfall. And note the ESP32 build is *already* running the heavy
games at 30 Hz video / 60 Hz emulation (`VIDEO_HALF_RATE` in `galagino.ino:714`) — there is no
slack left to give back.

Pac-Man (one Z80, no wavetable-heavy sound CPU) has enough margin to survive this. Galaga and
Digdug (three Z80s each), Frogger (two Z80s + AY), 1942 (two Z80s + bank switching) and Donkey
Kong (Z80 + i8048) do not, by a wide margin.

### The recommendation

**Build this for the Waveshare RP2350-PiZero instead.** It is the same form factor and the same
HDMI connector, `pico_shared/BoardConfigs.cmake:267` already has a `dviConfig_WaveShareRp2350`
entry with pins, and it changes all three constraints at once:

- **HSTX drives DVI in hardware** — core 1 is free for emulation, restoring galagino's original
  two-core split almost exactly.
- **Cortex-M33**, dual-issue, ~2× the M0+'s IPC, and the clock is decoupled from video timing
  so 300+ MHz overclocking is on the table.
- **520 KB SRAM** instead of 264 KB — the framebuffer-vs-ROM-caching tension in §4 disappears.
- USB host works alongside video (see §6), so real gamepads become possible.

You already have `plans/rp2350-port.md`. This plan and that one converge if you take this route:
keep that plan's phases, swap its SPI/ILI9341 video layer for the HSTX DVI path documented here.
That is the version I'd actually build.

The rest of this document is the RP2040 plan as asked, written so that everything except the
video/audio backend is shared with an RP2350 build.

---

## 1. What the DVI library gives you

From `~/Source/pico-infonesPlus`, you need `pico_lib/dvi` and `pico_lib/util` (both are
`INTERFACE` CMake libraries, C++, pulling in `hardware_dma/pio/interp/gpio/pwm`).

Board pin config (`pico_shared/dvi_configs.h`):

```cpp
constexpr dvi::Config dviConfig_WaveShareRp2040 = {
    .pinTMDS = {26, 24, 22},
    .pinClock = 28,
    .invert = false,
};
```

The API surface you actually use:

| Call | Purpose |
|---|---|
| `dvi::DVI(pio0, &cfg, dvi::getTiming640x480p60Hz())` | construct |
| `registerIRQThisCore()` / `start()` | called **on core 1** |
| `convertScanBuffer12bpp(line, buffer, 640)` | core 1 pulls one scanline, TMDS-encodes it |
| `getAudioRingBuffer()` | HDMI audio, `int16_t[2]` stereo samples |
| `setAudioFreq(48000, 0, 6144)` | CTS=0 auto-computes for the actual pixel clock |
| `getBlankSettings()` | top/bottom letterbox margins |

Two drive models exist in `FrensHelpers.cpp` — the scanline-lockstep one (`core1_main`) and the
framebuffer one (`coreFB_main`, reads `framebuffer[line * SCREENWIDTH]`). **Use the framebuffer
model.** Galagino renders 8 scanlines at a time in `render_line()` and does a full
`*_prepare_frame()` sprite pass up front; forcing that into per-scanline lockstep with a 31.5 kHz
DVI IRQ would be a rewrite of the render path for no benefit.

---

## 2. Geometry: 224×288 portrait into 640×480 landscape

Galagino's `render_line(c)` already produces scanlines `8c … 8c+7` of the **upright portrait
image** — `video.cpp:174` sets a 224×288 address window and each `tft.write()` is 224×8 pixels
in reading order. So source rows map straight onto destination scanlines. No rotation needed.

Scale factor options:

| Scale | Output | Aspect | Notes |
|---|---|---|---|
| 1× | 224×288 | correct | Tiny island in the middle of the screen. Fine for phase 1 bring-up. |
| **1.5×** | **336×432** | **correct** | Recommended. Nearly fills the 480 lines, uniform on both axes so pixels stay square. |
| 2× | 448×576 | correct | Doesn't fit — 576 > 480. |

**Go with 1.5×.** Vertical: emit 3 output scanlines per 2 source rows (pattern `A A B B` →
`A A B` is wrong; use `A, A/B blend or A, B, B` — simplest is nearest: source row
`(y*2)/3`). Horizontal: same 2:3 nearest map, precomputed once into a 336-entry `uint16_t`
index LUT so the inner loop is a plain gather. Centre with `x0 = (640-336)/2 = 152`,
`y0 = (480-432)/2 = 24`, and set `getBlankSettings().top/bottom = 24`.

The scaling happens **on core 1**, in the `coreFB_main`-equivalent loop, reading the 224×288
RGB565 framebuffer core 0 wrote. Core 0 pays nothing for it.

---

## 3. Core split and timing

```
Core 0                                  Core 1
------                                  ------
prepare_emulation()                     dvi.registerIRQThisCore()
loop {                                  dvi.start()
  emulate_frame()        ← Z80s         loop {
  *_prepare_frame()      ← sprites        for line in 0..479:
  for row in 0..35:                         scale+convert from framebuffer
    render_row(row) → framebuffer           dvi.convertScanBuffer12bpp(...)
    snd_transmit()       ← audio        }
}
```

A significant simplification falls out: on ESP32, emulation and video are separate FreeRTOS
tasks synchronised by `xTaskNotifyGive(emulationtask)` / `ulTaskNotifyTake`. Here they are both
just sequential code on core 0. **All the task-notification vblank plumbing disappears** —
`emulate_frame()` then render, in a loop. Frame pacing comes from a `time_us_32()` deadline at
the bottom of the loop instead of `vTaskDelay`.

The framebuffer needs no double-buffering *if* you accept tearing, which at these frame rates is
barely visible on a scaled-up arcade image. Double-buffering costs another 129 KB and you do not
have it (§4). Start single-buffered.

---

## 4. RAM budget — this is tight

RP2040 has **264 KB**.

| Item | Bytes |
|---|---|
| Framebuffer 224×288 RGB565 | 129,024 |
| DVI TMDS buffers (5 × 320 words × 3 lanes × 4 B) | 19,200 |
| DVI line buffers (5 × 640 × 2 B) | 6,400 |
| HDMI audio ring | ~4,000 |
| Z80 RAM (`RAMSIZE`, `emulation.c:550`) | 9,344 |
| Sprite table (128 × `sizeof(sprite_S)`) | ~512 |
| Scaling LUT (336 × 2 B) | 672 |
| Stacks, C++ runtime, misc | ~12,000 |
| **Subtotal** | **~181 KB** |
| **Free** | **~83 KB** |

Looks comfortable — but there is a trap:

**XIP cache pressure.** The RP2040 has a **16 KB** XIP cache. Galagino's ROM/tile/sprite data
lives in `.rodata` in flash (~250–400 KB across all six games), and the Z80 interpreter fetches
opcodes from it on *every instruction*, with essentially random access across a 16–48 KB ROM. A
16 KB cache against a 48 KB working set thrashes, and each miss is a QSPI round-trip that stalls
the M0+ hard. This alone could cost more than the IPC difference does.

**Mitigation:** copy the active game's Z80 program ROM into SRAM at game-select time and point
`RdZ80`/`OpZ80` at the SRAM copy. Pac-Man needs 16 KB; Galaga's three CPUs need ~28 KB.
That fits in the 83 KB free — but it competes with any other use of that space, and it's the
reason not to double-buffer. Tile/sprite/colour-map data can stay in flash: it's read in
sequential bursts during rendering, which the cache handles well.

Mark the hot code paths `__not_in_flash_func()` too — `Z80.c`'s `ExecZ80`, `RdZ80`, `WrZ80`,
and the per-game `*_render_row()` functions. That's a few KB of SRAM for a large win.

---

## 5. Audio

Galagino generates **24 kHz mono** (11,765 Hz when Donkey Kong is running — `audio_dkong_bitrate()`,
`galagino.ino:613`) into `snd_buffer` as `0x8000 + v` unsigned samples for the ESP32's I2S DAC.

Target is **48 kHz stereo `int16_t`** into `dvi_->getAudioRingBuffer()`, carried in HDMI data
islands. The Waveshare RP2040-PiZero has no audio jack, so HDMI audio is the only output.

Changes needed in a new `audio_pico.cpp`:
- Keep `snd_render_buffer()` and `audio_namco_waveregs_parse()` **unmodified** — pure integer
  math, no ESP-IDF dependency.
- Replace `snd_transmit()`'s `i2s_write()` with a ring-buffer push: convert unsigned-offset mono
  → signed, duplicate to both channels, and 2× upsample (24 k → 48 k is a straight sample repeat).
- **Donkey Kong's 11,765 Hz is the awkward case** — 48000/11765 is not an integer. Either
  resample properly (linear interpolation, cheap enough) or retune DKong's audio generation to
  12 kHz and accept a 2% pitch error, which is inaudible. Recommend the latter.
- The `WORKAROUND_I2S_APLL_PROBLEM` block exists purely for an ESP32 I2S PLL bug — **delete it**,
  along with the `dkong_obuf_toggle` half-buffer dance it forces.

Feed the ring from the same six-times-per-frame cadence the render loop already uses.

---

## 6. Input — and a real limitation

The board has a USB-A host port, but **PIO USB does not work on RP2040-PiZero alongside DVI**.
`BoardConfigs.cmake:183` says so explicitly, and the reason is structural: libdvi occupies PIO0
(three TMDS state machines plus clock), and PIO-USB needs a full PIO block of its own — RP2040
has only two, and the config sets `PIO_USB_USE_PIO 2`, which doesn't exist on RP2040. So
**USB gamepads are off the table on this board**. (On RP2350 they are not — another point in
its favour.)

Workable input paths, in order of preference:

1. **Wii Nunchuck over I2C** — galagino already supports this (`Nunchuck.h`, `NUNCHUCK_INPUT`
   in `config.h`, and you have local modifications in the working tree). Port the Arduino `Wire`
   calls to `hardware_i2c`; the protocol code is unchanged. Use `i2c1` on GPIO 2/3 to match the
   existing board config convention.
2. **GPIO buttons** — replace `pinMode(INPUT_PULLUP)`/`digitalRead()` with `gpio_init` +
   `gpio_pull_up` + `gpio_get`. Pick from GPIOs not taken by DVI (22, 24, 26, 28) or the SD card
   (18–21). GPIO 0–17 are largely free.
3. **NES pad via PIO1** — `pico_shared/nespad.cpp` + `nespad.pio` drop in if you want it.

---

## 7. Build system

New tree, side by side with the Arduino build (which keeps working):

```
galagino/
├── galagino/              ← existing ESP32/Arduino sources, untouched
└── pico/
    ├── CMakeLists.txt
    ├── pico_sdk_import.cmake
    ├── src/
    │   ├── main.cpp           ← from galagino.ino: setup/loop/render_line/buttons_get
    │   ├── video_dvi.cpp      ← framebuffer + core1 scale/convert loop (replaces video.cpp)
    │   ├── audio_pico.cpp     ← HDMI audio ring feed (replaces the I2S block)
    │   ├── input_pico.cpp     ← GPIO / nunchuck
    │   ├── nunchuck_pico.cpp  ← Wire → hardware_i2c
    │   └── config_pico.h      ← pin map, replaces config.h's TFT/BTN section
    └── lib/dvi, lib/util      ← git submodule of fhoedemakers/pico_lib
```

Notes:
- `pico_lib/dvi` is **C++** (`std::vector`, `std::array`, namespaces). The top-level target must
  be C++; galagino's `Z80.c`, `i8048.c`, `emulation.c` stay C and get `extern "C"` wrappers.
- `galagino.ino` must become `main.cpp` with explicit `#include`s and forward declarations —
  the Arduino preprocessor's implicit prototype generation is gone.
- Add `pico_lib` as a submodule rather than copying, so upstream fixes flow in.
- Per-game builds via `-DENABLE_PACMAN` etc. — `config.h`'s `SINGLE_MACHINE` logic works as-is
  and matters more here, since a Pac-Man-only build is the realistic deliverable.

---

## 8. Phases

Each phase should end in something observable on a real monitor.

**Phase 1 — Scaffold.** CMake project, pico_lib submodule, boots at 252 MHz, core 1 runs DVI,
core 0 fills the framebuffer with a test pattern. *Verify: colour bars at 640×480 on the HDMI
output, stable, correct colours (`invert = false` for this board).*

**Phase 2 — Geometry.** 224×288 framebuffer, 1.5× nearest-neighbour scaler on core 1, centred
with letterbox margins. *Verify: a 224×288 checkerboard lands at 336×432 centred, square pixels,
no shimmer at the scale boundaries.*

**Phase 3 — Emulator core, headless.** `Z80.c`, `i8048.c`, `emulation.c` compile and link
unmodified except for `millis()`/`micros()` → `to_ms_since_boot()`/`time_us_32()`,
`esp_random()` → `get_rand_32()`, `ESP.restart()` → `watchdog_reboot()`. Run Pac-Man's
`emulate_frame()` in a loop with no video. *Verify: no faults for 60 s; `printf` a checksum of
video RAM each frame and confirm it changes plausibly.*

**Phase 4 — Pac-Man on screen.** Wire `render_line()` into the framebuffer, sequential core-0
loop, `time_us_32()` frame pacing. *Verify: attract mode runs and is recognisable; measure and
print actual achieved frame rate — this number decides whether phases 7–9 are worth starting.*

**Phase 5 — Input.** Buttons and/or nunchuck. *Verify: coin + start, Pac-Man is playable.*

**Phase 6 — Audio.** Ring-buffer feed at 48 kHz stereo. *Verify: Pac-Man's intro melody and
waka-waka at correct pitch through the monitor's speakers; no underrun crackle over 5 minutes.*

**Phase 7 — Optimisation.** This is where the RP2040 build lives or dies. In order of expected
payoff: copy the active Z80 ROM to SRAM; `__not_in_flash_func` the interpreter and render path;
`-O3` on `Z80.c`; consider a computed-goto dispatch in place of the `switch` in `ExecZ80`.
*Verify: re-measure frame rate against the phase 4 baseline after each change individually.*

**Phase 8 — Remaining games, one at a time, gated on phase 7's numbers.** Donkey Kong first
(2 CPUs, lightest of the rest), then Frogger, 1942, then Galaga and Digdug. *Verify each: attract
mode at a measured frame rate. Expect to stop early.*

**Phase 9 — Menu and polish.** `render_logo()`, game selection, master attract timeout.
Skip entirely if only Pac-Man survives — build with `SINGLE_MACHINE`.

**Phase 10 — WS2812 marquee (optional).** PIO1 state machine, `pico_shared/ws2812.pio` drops in.

---

## 9. What ports unchanged vs. what needs work

**Unchanged:** `Z80.c/h`, `Tables.h`, `i8048.c/h`, all `*_rom*.h` / `*_tilemap.h` /
`*_spritemap.h` / `*_cmap*.h` / `*_logo.h` / `*_sample_*.h` data headers, all six per-game
`*.h` render/emulation headers, `emulation.h`'s `MACHINE_IS_*` macros, `dip_switches.h`,
`tileaddr.h`, `romconv/*.py`.

**Light adaptation:** `emulation.c` (timing/RNG/reset calls only), `snd_render_buffer()` and
`audio_namco_waveregs_parse()` (output stage only).

**Rewritten:** `video.cpp` → `video_dvi.cpp`; the I2S block in `galagino.ino` → `audio_pico.cpp`;
`leds.cpp` (FastLED → PIO); `Nunchuck.h` (Wire → `hardware_i2c`); `galagino.ino`'s
setup/loop/task structure → `main.cpp`.

---

## 10. Risk summary

| Risk | Severity | Mitigation |
|---|---|---|
| Core 0 can't sustain the heavy games | **High — expected to materialise** | Ship Pac-Man; move to RP2350-PiZero for the rest |
| 16 KB XIP cache thrashing on Z80 fetches | **High** | Copy active ROM to SRAM; `__not_in_flash_func` hot paths |
| Sysclk locked at 252 MHz, no OC headroom | **High, unfixable on RP2040** | None — it's why RP2350 is the recommendation |
| No USB gamepad support alongside DVI | Medium | Nunchuck (already supported) or GPIO buttons |
| RAM too tight for double-buffering + ROM caching | Medium | Single-buffer, accept tearing |
| DKong 11,765 Hz → 48 kHz resampling | Low | Retune to 12 kHz, 2% pitch error is inaudible |
| C/C++ linkage across the emulator core | Low | `extern "C"` wrappers |

---

## 11. Suggested decision point

Build **phases 1–4 for RP2040** — that's maybe a weekend, and phase 4 ends with a measured
Pac-Man frame rate on real hardware. That number is worth more than any further estimation in
this document.

If Pac-Man lands comfortably above 60 Hz with headroom, continue. If it lands near or below,
order an RP2350-PiZero: phases 1–6 port across almost verbatim (same library, same board
pinout family, same geometry work), and the HSTX path frees core 1 for the emulation that the
other five games need.

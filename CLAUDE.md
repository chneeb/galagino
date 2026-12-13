# Galagino — Claude Notes

## Project Overview

ESP32 arcade emulator running six machines on a 320×240 SPI TFT: Pac-Man, Galaga,
Donkey Kong, Frogger, Digdug, 1942. Upstream is an Arduino sketch, not a CMake project —
`galagino/galagino.ino` is the entry point and the Arduino IDE / arduino-cli builds it.

The arcade screen is **224×288 portrait**, drawn into a 240×320 TFT with an 8/16 px offset
(`TFT_X_OFFSET` / `TFT_Y_OFFSET`).

## Architecture

**Core split (FreeRTOS, ESP32):**
- Core 0 — `emulation_task()` → `emulate_frame()`, the Z80 / i8048 CPUs
- Core 1 — `loop()` → `update_screen()`, rendering + SPI + audio
- Synchronised by `xTaskNotifyGive(emulationtask)` once (or twice, at half rate) per screen update

**Render pipeline** — there is no full framebuffer. `frame_buffer` is a single 224×8 tile row
(`galagino.ino:804`). Each frame: `*_prepare_frame()` walks the sprite table, then
`render_line(0..35)` fills that one row buffer and `tft.write()` DMAs it out, 36 times.

**Frame rate.** At the default 40 MHz SPI clock, `VIDEO_HALF_RATE` kicks in
(`galagino.ino:714`): video runs at 30 Hz, emulation still at 60 Hz. Only displays that
tolerate an 80 MHz SPI clock get full 60 Hz video. **The ESP32 build has no performance
slack** — this matters for any port.

**Audio.** 24 kHz mono via the ESP32's built-in I2S DAC; Donkey Kong switches to 11,765 Hz
(`audio_dkong_bitrate()`). `snd_transmit()` is called 6× per screen update.
`WORKAROUND_I2S_APLL_PROBLEM` exists solely for an ESP32 I2S PLL bug — it is not
functionality, and any port should drop it along with the `dkong_obuf_toggle` half-buffer
dance it forces.

**Per-game code** lives in headers, not .c files: `pacman.h`, `galaga.h`, `dkong.h`,
`frogger.h`, `digdug.h`, `1942.h`, each defining `*_prepare_frame()` / `*_render_row()`.
Dispatch goes through the `MACHINE_IS_*` / `*_BEGIN` / `*_END` macros in `emulation.h`.

**Z80 core** is Marat Fayzullin's emulator (`Z80.c`, `Tables.h`, `Codes*.h`) — untouched
upstream code, portable C. Same for `i8048.c` (Donkey Kong's audio sub-CPU).

## ROM data

ROMs are **not** in the repo as binaries you can load at runtime — the python scripts in
`romconv/` convert MAME ROM sets into C arrays in `*_rom*.h`, `*_tilemap.h`, `*_spritemap.h`,
`*_cmap*.h`. Run `romconv/conv.sh` after dropping ROM files into `roms/`. Regenerate rather
than hand-editing any `*_rom*.h`.

`roms/` currently holds an untracked Pac-Man set (`pm1_*`).

## Local hardware setup

The working tree carries **uncommitted local config** — do not "clean these up":

- `config.h` — `CHEAP_YELLOW_DISPLAY_CONF` enabled (CYD board: ILI9341, SPI on 12/13/14,
  CS 15, DC 2, backlight 21), `TFT_VFLIP` on, audio on GPIO 26 (`SND_LEFT_CHANNEL`)
- `Nunchuck.h` — swapped from `Nunchuk` to **`NESMiniController`** over I2C (SDA 22, SCL 27),
  d-pad + A/B replacing the analog stick + Z/C. Analog-stick code is commented out, kept
  in place rather than deleted.

Input is nunchuck-style I2C only in this config; `BTN_START_PIN 0` is the boot button and
there is no separate coin button (start doubles as coin).

## Raspberry Pi Pico 2 (RP2350) ports

Three ports, all six machines, all built from the unchanged `../galagino` emulation sources:
`galagino_picocalc/` (PicoCalc, works), `galagino_pizero/` (RP2350-PiZero DVI, works on a monitor)
and `galagino_dvi/` (HSTX DVI board / Olimex RP2040-PICO-PC, works on the Olimex). Plans in `plans/`.

**`galagino_picocalc/`** is the PicoCalc port: a pico-sdk build that compiles the unchanged
`../galagino` emulation sources. See its README for
build, flash and keys. Board-independent code (menu, rendering, sound, input logic, ESP32 stand-ins,
machine selection) lives in **`galagino_pico_common/`** and is shared by both RP2350 ports; each
board supplies `platform_buttons()` and `platform_audio_set_rate()`. **`galagino_pizero/`** is the
RP2350-PiZero DVI port: line-doubled 374×480, NES Mini pad on I2C1 GP2/GP3, USB gamepad/keyboard
on the **native** USB-C port (PIO-USB variant removed), UART0 console, HDMI audio at 48 kHz,
on-screen diagnostics. **480 unique lines via the direct path** (core 0 converts to encoder-ready
rows, core 1 only encodes); in the menu, Left toggles diagnostics and Right cycles the layout
(DOUBLE 374×480 / WIDE 448×432 / ASPECT 336×432). Works on hardware; **WIDE is the default**. HDMI sound works; 1942 plays well; Galaga at 60 Hz with core 1 at 48%.
Digdug: EMU 7.7 + DRAW 9.1 ms = 16.8 ms per 16.67 ms frame, so ~99% speed at 60 Hz. The conversion
in DRAW is the easiest place to save time.
Hardware (2026-09-26): DVI works (a monitor stretched it to 16:9 despite the 4:3 AVI InfoFrame),
a USB keyboard works on PIO-USB without 5 V. The SNES-clone USB pad (`0079:0011`) did nothing over
PIO-USB but **works on the native USB-C port**, even without an OTG cable, as in frank-snes. Confirmed 2026-09-26. The "USB PIO" port doesn't work with it. It needs a fixed byte map (d-pad bytes 3/4), since the generic HID parser misreads it.
Pac-Man: emu 2.7 ms, draw 3.2 ms, core 1 35%, 0 missed lines. I2C NES pad and
per-game timing not yet tested. `pico_lib` lives in `galagino_pizero/pico_lib`. **Pac-Man works on the PicoCalc hardware (2026-09-25):** 60.6 Hz, video 14.06 ms/frame, emulation
1.7 ms/frame. The **six-game build** (menu, all sound paths, auto 30 Hz fallback, per-row timing)
runs on hardware. **All six machines verified at 60 Hz with sound** (2026-09-25); numbers in the plan's benchmark table. The worst frame is 14.7 ms (1942) of 16.5 ms. The DMA takes ~382 us per row; Digdug, 1942 and the menu render some rows slower than that but stay in budget. 1942 audio uses upstream's AY_VOL 4, since two AYs at the old 10 clipped. Upstream AY code ignores envelopes. `main.c` is a C port of `galagino.ino`. Fixes over upstream:
the Namco wavetable pick is a real if/else chain, and the DK audio read pointer only advances
when a buffer is queued.

**`galagino_dvi/`** (2026-12-06; **works well on the Olimex**, DVI board build untried) is the HSTX port for a Pico 2 on the
**DVI board** (`-DGALAGINO_BOARD=dvi`) or the **Olimex RP2040-PICO-PC** (`-DGALAGINO_BOARD=olimex`,
D1/D2 swapped), the boards pico-scumm and PicoGameDos run on. `lcd.c`/`hdmi.c` come from PicoGameDos'
`boards/dvi` (480 separate lines via a per-line callback, RGB555, audio ring at 44.1 kHz instead of
doubled 22 kHz); layouts, overlay and core split follow `galagino_pizero`; 288 MHz at 1.20 V by
default, 384 MHz / 1.35 V as PicoGameDos. USB input (`usb_input.c`, `hidparser/`, `tusb_config.h`)
moved to `galagino_pico_common/usb_host/` (a subfolder: the host `tusb_config.h` on the PicoCalc's
include path breaks its USB stdio), `font_8x8.h` to `galagino_pico_common/`. uf2loader: only the PicoCalc build supports it
(Esc in the menu exits to it, via the watchdog scratch handshake); the DVI boards flash directly.
ROM sets and `Z80-081707.zip` are in `~/Downloads/mame/` (MAME zips): unzip with `-j` into `roms/`,
then `romconv/conv.sh` (generated headers and `Z80*`/`Codes*` are untracked).

- `plans/rp2350-port.md` — **ClockworkPi PicoCalc** (Pico 2 / RP2350, built-in 320×320 SPI panel).
  This is the preferred target.
- `plans/rp2040-pizero-dvi-port.md` — Waveshare RP2040-PiZero with DVI/HDMI; reassessed
  2026-12-13 (section at the top): own PIO driver after PicoGameDos, benchmark results
- `plans/invaders-arkanoid.md` — assessment (not started) of adding Space Invaders (small: 8080 on
  the Z80 core, bitmap video, sound samples missing) or Arkanoid (68705 MCU; bootleg set avoids it)

**Findings worth not re-deriving:**

- **The 252 MHz DVI clock lock is not real** (corrected 2026-12-13). PIO DVI needs clk_sys =
  10× the pixel clock, but the pixel clock can rise if the extra pixels go into the horizontal
  blanking: PicoGameDos' `boards/pizero` runs 640×480 at 59.95 Hz with **384 MHz** (38.4 MHz pixel
  clock, 1220 pixels a line, porches 192/146/242, same 31.47 kHz line rate) on the user's
  RP2350-PiZero and monitor. pico_lib takes the porches from its `Timing` and computes CTS from
  clk_sys, so this would be a small change. Not applied to `galagino_pizero` (user's choice).
  Non-standard pixel clocks may upset some TVs: keep 252 as an option.
- **RP2040 benchmark (2026-12-13, `galagino_rp2040_bench/`, one generic RP2040, flash clk_sys/4,
  attract mode, 30 s warm-up):** the M0+ is only ~1.0–1.6× slower than the RP2350's M33 on the
  emulation, not 2×. Emulation max per frame at 252 / 315 / 360 MHz: Galaga 11.6 / 9.2 / 8.1 ms,
  Digdug 12.2 / 9.8 / 8.5, the rest ≤ 7.7 at 252. The chip ran 360 MHz at 1.30 V. Drawing at 360:
  Digdug 5.1 (max 6.1), others ≤ 2.9; a naive RGB565 → 8-bit LUT conversion of the 224×288 frame
  costs 5.9 / 4.7 / 4.1 ms. Table in `plans/rp2040-pizero-dvi-port.md`.
- **Core 1 is not fully consumed by TMDS encoding** (the old claim). pico_lib's RP2040-style
  interpolator encoder used 35% of core 1 on the RP2350 with line doubling. A PicoGameDos-style
  driver (DMA block lists, margins as one repeated black word, each source row encoded once,
  doubled pixels from per-lane pair tables) should need ~15–20%.
  Conclusion now: **an RP2040-PiZero port with all six games at 60 Hz looks realistic at
  315–360 MHz**, with core 0 emulating and core 1 drawing + scan-out (the ESP32's split). At
  252 MHz Digdug would need 30 Hz video.
- **The RP2350's M33 has no MVE/Helium** (DSP extension only) and **no I-cache** (16 KB XIP cache).
  The SPI panel clock, not the MCU, caps video at 30 Hz on a 40 MHz panel.
- **PicoCalc display:** drive it the shapones way (`~/Source/shapones/samples/v3/picocalc.cpp`):
  PIO0 SPI at 75 MHz (300 MHz sysclk / 4), `COLMOD 0x65` RGB565. A 224×288 frame takes ~13.8 ms,
  so 60 Hz fits. Not tiny_agi's `lcdspi` path, which uses 18-bit colour at 50 MHz (~31 ms/frame).
- **DVI port feasibility on RP2350-PiZero, from measured PicoCalc numbers:** emulation plus drawing
  on one core at 252 MHz fits 60 Hz for Galaga (~9.3 ms), 1942 (~11.2 ms) and the lighter games.
  Digdug (~16.3 ms avg, 17.4 max) needs 30 Hz video. Table in `plans/rp2350-port.md`. Remaining
  unknowns: 288-line geometry (undoubled DVI mode) and the TV's 5 V requirement.
- **`pico_lib` DVI always doubles pixels horizontally** (320 source → 640 out) and hard-codes line
  doubling (`line * 2` in the DMA IRQ). So a sharp, correctly shaped 1.5× (336×432) would need the
  full-resolution encoder (in `tmds_encode.S`, but without C setup in `pico_lib`).
  `pizero_dvi_proto/` patches line doubling into a runtime setting and measures core 1 load for
  three layouts. **Update (2026-09-26, later): 480 unique lines WORK** once pico_lib uses the SIO
  TMDS encoder, core 1 is kept off flash, and the direct variant's line size bug is fixed:
  `proto_480_direct` = 43% core 1, 0 missed lines, all 288 rows shown at 1.5×. Not yet in the
  port. `proto_480` (core 1 converting via pico_lib's line queue) still fails (8% busy, most
  lines missed; cause unknown), so a 480 port should use the **direct path** (core 0 converts). Earlier result: **480 unique lines failed** (red screen = missed lines), so
  **a PiZero port uses the line-doubled mode**: 224×288 shrunk to 187×240 source pixels = 374×480.
  Dropping 1 in 6 rows/columns loses 1-pixel lines (Pac-Man walls). A per-channel-max scaler
  over the 2×2 covered source pixels (DSP `usub8`/`sel`) fixed that but **overloaded core 1**
  (lots of red flicker) and was removed (git history, commit `9679606`). `DVI_ALTERNATE_DROP`
  (odd/even frames drop different rows/columns) works and is free; the 480-line WIDE/ASPECT
  layouts avoid dropping rows altogether.
- **Forks worth porting instead of upstream** (details in `plans/rp2350-port.md` §6):
  `VirtualClaudioBoy/GalaginoPlus` (48 games; 6502/6809/6803 cores; `machineBase` class per game;
  platform layer split into `emulation/{video,audio,input,nunchuck}.cpp`) and `speckhoiler/galagino`
  (30 games). `Beaumotplage/galapico` already runs upstream on a Pico 2 at the **stock 150 MHz**,
  with only Digdug halved to keep up.
- **RP2350 flash divider:** `PICO_FLASH_SPI_CLKDIV` does nothing on RP2350 unless
  `PICO_EMBED_XIP_SETUP=1` is also set. Without it `.boot2` is empty and flash keeps the bootrom's
  timing. Both must be set before `pico_sdk_init()`. Verify with the `.boot2` section size
  (256 bytes) and the M0_TIMING literal (`0x40000204` = divider 4, RX delay 2).
- **PicoCalc audio** is GP26 = left, GP27 = right, both on PWM slice 5 (ClockworkPi's MicroPython
  `boot.py` and PicoMite). The panel is an ST7365P (spec PDF in `~/Source/PicoCalc`).
- **pico_lib never used the RP2350's SIO TMDS encoder** (asm present, C side always took the
  RP2040 interpolator path); galagino_pizero now does, as PicoDVI does. `pico_lib`'s encoder
  takes the *640* line buffer size and encodes its first 320 pixels doubled; passing 320 (as
  `pizero_dvi_proto`'s direct variant did) misaligns the lanes (a blue "shadow").
- **Core 1 on the PiZero must never fetch from flash**, code or data. Core 0 streaming the menu
  logos thrashes the 16 KB XIP cache, and any flash access on core 1's per-line path then misses
  DVI lines (red flicker). Watch for implicit calls: newlib `memset`/`memcpy` (GCC also turns fill
  loops into them), SDK `interp_save/restore`, lambdas (they don't inherit `__not_in_flash_func`),
  and const data like the timing table. Fixed via `ram_wrappers.c` + `--wrap`. To check, run
  `objdump -D -j .data` and look for `*_veneer` calls from core 1 functions.
- **Force-include trick:** each board's config (`galagino_picocalc/picocalc_config.h`, `galagino_pizero/pizero_config.h`) defines `_CONFIG_H_`, so the CYD
  `galagino/config.h` becomes a no-op even though upstream includes it with quotes.
- RP2040's **16 KB XIP cache** (same size as the RP2350's): the benchmark ran everything from
  flash and still fits; copying the active ROM into SRAM is extra headroom, not a must.
- **All six games' colours fit 8 bits per pixel losslessly** (`romconv/cmapconv.py`): Pac-Man,
  Galaga, Frogger bbgggrrr, DK rrrgggbb, 1942 a 256-entry 4-4-4 PROM. A 4 KB RGB444 → index table
  per game keeps them distinct (3-bit levels stay distinct in 4 bits).
- **USB on the RP2040-PiZero:** libdvi owning PIO0 blocked PIO-USB, but the plan is the native
  USB port (TinyUSB host), as `galagino_pizero` does. The native controller has its own 48 MHz
  PLL, so the system clock doesn't matter. PIO-USB would need a multiple of 12 MHz (315 isn't).
  Whether the RP2040-PiZero powers VBUS on that port is untested.
- RP2350-PiZero **cannot use HSTX**: its TMDS pins are GPIO 32–38 (`pico_shared/dvi_configs.h:32`),
  outside HSTX's GPIO 12–19. It runs the same PIO libdvi path as the RP2040 (252 MHz in
  `galagino_pizero`, 384 possible, see above). Its gains are only the M33 core 0, 520 KB SRAM and a third PIO
  (so PIO-USB works alongside DVI).
- **RP2350-PiZero on a TV is SETTLED as a hardware problem, not a software one.** The board
  doesn't route 5 V to HDMI pin 18 (source-present), and many TVs stay dark without it. It also
  doesn't power USB VBUS, so there's no USB keyboard or gamepad without injecting 5 V. Signalling
  mode was ruled out: msx2pico runs full HDMI mode with InfoFrames on this board and the TV still
  stays dark. Don't re-investigate DVI/HDMI toggles. Fix: VSYS → 100 Ω → HDMI pin 18 (hard to
  solder on mini-HDMI). Source: `~/Source/tiny_agi/tinyagi-rp2350` notes and `~/Source/msx2pico/CLAUDE.md`.
- **The RP2040-PiZero works on regular TVs.** It routes 5 V to pin 18; tiny-agi's
  `tinyagi_dvi_rp2040` target runs on RP2040 hardware. That answers the open question the
  shelving was waiting on.

**Status:** the RP2040-PiZero port is being started again on branch `rp2040-pizero` (from
`galagino-dvi-olimex`), as its own folder (`galagino_rp2040_pizero/`) with a new PIO DVI driver in
`galagino_pico_common/pio_dvi/`; `galagino_pizero` stays untouched. **Driver verified
2026-12-13:** `dvitest` shows a correct picture with HDMI audio on the user's monitor at 252,
315, 360 and 384 MHz (1.30 V above 252), 0 late rows. Core 1 load 65 / 49 / 43 / 40%; the
row encoder must stay in asm (`pio_dvi_enc.S`; the C loop overloaded core 1). Numbers in the
plan. The mode lives in a watchdog scratch register, so a power cycle loses it: one build per
clock. **Pac-Man works on the monitor with sound and a USB gamepad on the native port
(2026-12-13)**; all six run at 60 Hz at 360 MHz (Digdug draw 14.1 of 16.7 ms). Core 0 emulates,
core 1 draws in the driver's idle function; the RGB565 → 8-bit conversion must stay asm
(`convert.S`; C made Pac-Man 30 Hz). Menu only ~23 Hz (shared `render_logo()` re-walks the RLE). Until it works, for DVI on a TV with all six games use `galagino_dvi/` on the Olimex RP2040-PICO-PC with a Pico 2 (HSTX, 5 V on HDMI);
the PicoCalc port covers the handheld case.

## Conventions

- Upstream style: 2-space indent, `snake_case`, per-game logic in headers
- `Z80.c` / `Codes*.h` / `Tables.h` / `i8048.c` are vendored — leave them alone
- Machines are compiled in/out via `ENABLE_*` in `config.h`; disabling all but one sets
  `SINGLE_MACHINE`, which drops the boot menu

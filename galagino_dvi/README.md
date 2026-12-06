# Galagino on a Pico 2 with DVI/HDMI over HSTX (DVI board, Olimex RP2040-PICO-PC)

All six Galagino machines on HDMI, for the two HSTX boards that pico-scumm and PicoGameDos already
run on. Builds the unchanged emulation code from `../galagino` and the board-independent menu,
rendering, sound and USB input from `../galagino_pico_common`.

| Board | Build | Firmware |
|---|---|---|
| **DVI board**: a Pico 2 with an HDMI connector on GPIO 12–19 (pico-snes' / frank-snes' M2 wiring) | `-DGALAGINO_BOARD=dvi` | `galagino_dvi.uf2` |
| **Olimex RP2040-PICO-PC** with a Pico 2 plugged in (HDMI lanes D1/D2 swapped) | `-DGALAGINO_BOARD=olimex` | `galagino_olimex.uf2` (works) |

**Status (2026-12-06): works well on the Olimex board; the DVI board build is not yet tried.** The video and audio drivers come from
PicoGameDos, where both boards work. RAM: 412 KB static (the two 184 KB frame buffers), ~107 KB heap
left.

| File | Purpose |
|---|---|
| `main.c` | Core 0: emulation, drawing, pacing, audio resampling, stats, overlay. Core 1's per-line function |
| `lcd.c` | 640×480p60 over HSTX from core 1, no frame buffer (from PicoGameDos' `boards/dvi/lcd.c`) |
| `hdmi.c` | HDMI audio packets at 44.1 kHz, InfoFrames (from PicoGameDos' `boards/dvi/hdmi.c`) |
| `board.h` | HSTX pins and lane order per board |
| `dvi_config.h` | Force-included build config. Defines `_CONFIG_H_` so the CYD `config.h` is skipped |

## Build

```sh
cd galagino_dvi
export PICO_SDK_PATH=~/Source/pico-sdk
cmake -S . -B build-dvi    -G Ninja -DGALAGINO_BOARD=dvi    && ninja -C build-dvi
cmake -S . -B build-olimex -G Ninja -DGALAGINO_BOARD=olimex && ninja -C build-olimex
```

Options:

- `-DGALAGINO_SYS_CLK_MHZ=288` (default). HSTX needs 126 MHz: `clk_sys / 2` at 252 MHz, otherwise
  the USB PLL makes it and USB runs from the system PLL, so the clock must be a multiple of 48 MHz.
  288 MHz runs at 1.20 V. 384 MHz is what PicoGameDos runs on both boards (at 1.35 V, since 1.30 V
  left the Olimex black). Use it if a game can't hold 60 Hz.
- `-DGALAGINO_VREG=VREG_VOLTAGE_1_30` overrides the voltage.
- `-DDVI_HDMI_AUDIO=OFF` sends plain DVI without sound, for a monitor that rejects HDMI packets.

## Flashing

Hold BOOTSEL while plugging the Pico in, then copy the UF2 or run `picotool load -x <uf2>`. These
boards don't use uf2loader. A Pico 2 that had uf2loader keeps its partition table:
`picotool erase -a`, then `picotool reboot -u`, then load (pico-scumm's README, "Olimex
RP2040-PICO-PC").

## How it works

- **Video:** 640×480p60, 480 unique lines, the same three layouts as the PiZero port, cycled with
  **Right in the game menu**:

  | Layout | On screen | Rows | Columns |
  |---|---|---|---|
  | DOUBLE | 374×480, correct 4:3 shape | 240 of 288, each shown twice | 187 of 224 |
  | **WIDE** (default) | 448×432 | all, 1.5× | all, sharp, 33% too wide on a 4:3 screen |
  | ASPECT | 336×432, correct shape | all, 1.5× | 168 of 224 |

  `DVI_MODE` in `dvi_config.h` sets the starting layout, and `DVI_ALTERNATE_DROP` alternates the
  dropped rows/columns per frame.
- **Split:** core 0 emulates, then draws each 8-line tile strip and converts it into RGB555 rows in
  one of two frame buffers (as on the PiZero). Core 1 runs the HSTX scan-out interrupts and, for each
  of the 480 lines, picks the source row and doubles its pixels into a ring of 8 line buffers just
  before the line is sent. HSTX encodes TMDS in hardware, so core 1 has little to do. Everything on
  core 1 runs from RAM.
- **Audio:** the core's 24 kHz (Donkey Kong: 11,765 Hz) is resampled linearly to 44.1 kHz and sent as
  HDMI audio. Core 0 keeps ~36 ms queued.
- **Pacing:** emulation waits for the next DVI frame (59.5 Hz). After 10 late frames in a row, a
  game drops to 30 Hz video while still emulating at 60 Hz.

## Controls

USB gamepads and keyboards on the **Pico's own USB port** (TinyUSB host), directly or through a
hub, as on the PiZero port (`../galagino_pico_common/usb_host/usb_input.c`):

- **Known pads** (SNES clones `0079:0011` etc.) use fixed byte maps. **Other HID pads** are decoded
  from their report descriptor. XInput pads are not supported.
- **Keyboards:** arrows move, Space/Ctrl/Z/X fire, 5 or C coin, 1 or Enter start, Esc (hold 1 s)
  back to the menu.
- **In the game menu:** Left toggles the diagnostics, Right cycles the layout.

The port needs 5 V for the device. On the Olimex the micro-USB socket only powers and charges (no
data lines), so the pad goes on the Pico's port through an OTG adapter, and it has power only while
the micro-USB socket is plugged in.

## Console and diagnostics

UART0 at 115200 (TX GP0; on the Olimex its debug UART connector), every 2 s:

```
machine 2: video 60Hz | draw avg … max … us | emu avg … max … us | dvi restarts 0, late lines 0, missed packets 0 | audio dry 0
```

`draw` + `emu` must stay under ~16,800 us for 60 Hz. `restarts` (the stream broke and restarted),
`late lines` (a line sent before core 1 filled it) and `missed packets` (an HDMI packet missed its
line) should stay 0. `audio dry` counts samples sent as silence because the ring ran empty. The
same numbers, plus the USB state, show in the margins with the overlay on (Left in the menu).

# Adding Space Invaders or Arkanoid — Assessment

**Status:** Assessment only (2026-12-06), nothing implemented. **Recommendation:** Space Invaders
first; Arkanoid via the bootleg set if at all.

## ROM sets (`~/Downloads/mame/`)

- **`invaders.zip`**: complete parent set, four 2 KB program ROMs (`INVADERS.E`..`.H`, 8 KB). No
  graphics ROMs: the screen is a 1-bit bitmap in RAM.
- **`arkanoid.zip`**: old-style merged zip with clones mixed in. Parent set by CRC:
  - program `A75_01-1.ROM` (5bcda3b0), `A75_11.ROM` (eafd7191)
  - graphics `ARKANOID.3/.4/.5` (038b74ba, 71fae199, c76374e2)
  - colour PROMs `07.BPR`, `08.BPR`, `09.BPR`
  - 68705 MCU `ARKANOID.UC` (515d77b6): CRC doesn't match the dump recalled from current MAME;
    may be an old reconstruction (unverified)
  - MCU-less bootlegs: `ARKGC.1/.2` (probably "Game Corporation"), `E1.6D`/`E2.6F`; they reuse
    the parent's graphics

## Work common to any new machine

1. `galagino/emulation.h`: new `MCH_*`, `*_BEGIN`/`*_END`. Every existing macro's `#if` lists all
   other machines, so all need editing. `galagino_pico_common/machines_config.h`: `ENABLE_*` and
   the `SINGLE_MACHINE` test.
2. A per-game header (`invaders.h` / `arkanoid.h`): memory map, I/O, `*_run_frame()`,
   `*_prepare_frame()`, `*_render_row()`, plus dispatch in `emulation.c`.
3. `galagino_pico_common/galagino_core.c`: render and sound dispatch, menu logo (PNG →
   `romconv/logoconv.py`). The menu already scrolls above 3 machines.
4. `romconv/conv.sh` lines (`romconv.py` handles program ROMs as is).
5. Board code (`galagino_dvi`, `galagino_pizero`, `galagino_picocalc`) needs almost nothing. The
   ESP32 `galagino.ino` has its own dispatch (~85 machine references) if it should get them too.

## Space Invaders (small)

- **CPU:** 8080 at 2 MHz on the existing Z80 core. IM0 already handles RST 08 (mid-screen) and
  RST 10 (vblank) (`Z80.c` `IntZ80`). Only known difference: parity/overflow flag after
  arithmetic; old MAME ran it on a Z80 core.
- **Video:** 7 KB bitmap at 0x2400. Rotated 256×224 → 224×256, fits 224×288 with 16 px margins.
  Each 8-line row is a bit transpose of 8 bytes, cheaper than any current game. Red/green bands
  are cabinet cellophane: a fixed colour per row.
- **Extras:** shift register on ports 2/3/4; dips and inputs on ports 1/2.
- **Sound:** the open question. Analog circuits; emulators use recorded samples (UFO, shot,
  explosions, four march notes), not in the zip. Supply samples (converted like
  `dkong_sample_*.h`) or synthesise; otherwise silent.
- **Size:** ~300-line header plus menu/build changes.

## Arkanoid (bigger)

- **CPU:** Z80 at 6 MHz, ~100k cycles/frame (Galaga runs ~150k), fine.
- **Video:** 3bpp chars (like 1942 in `tileconv.py`), RGB444 PROMs (`cmapconv.py`, 1942 pattern),
  32×32 tilemap with gfx/palette bank bits, a few small sprites. Rotated 224×256.
- **Sound:** one AY-3-8910; existing Frogger/1942 AY code, new clock/volume constants.
- **Controls:** spinner faked from left/right at a fixed speed.
- **68705 MCU** (protection, probably the spinner too); no core here. Either write a 68705 core
  and run `ARKANOID.UC` (only worth it if that image works), or use the bootleg (`ARKGC.1/.2`)
  with a handful of protection reads handled in code: much less work, but not the original set.
- **Size:** 500+ line header plus tile/colour conversion, plus a CPU core for the original set.

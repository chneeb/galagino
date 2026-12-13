/*
 * pio_dvi_enc.S - pio_dvi's row encoder (Thumb-1: RP2040 and RP2350)
 *
 * void pio_dvi_encode_row(const uint8_t *src, uint32_t *d0, const uint32_t *pal, int n)
 *
 * For each of n source pixels c: pal[4c .. 4c+2] (the colour's TMDS pair
 * words for lanes 0, 1, 2, loaded with one ldm) to d0[x], d0[x + LANE]
 * and d0[x + 2 LANE] (LANE = PIO_DVI_MAX_W words: the row buffer's lanes).
 * n a multiple of 4. ~16 cycles a pixel on the M0+ (GCC's C: ~40).
 * In RAM: it runs in core 1's row interrupt.
 */
#include "pio_dvi_cfg.h"

  .syntax unified
  .thumb

  .section .time_critical.pio_dvi_encode_row, "ax"
  .global pio_dvi_encode_row
  .type pio_dvi_encode_row, %function
  .thumb_func
pio_dvi_encode_row:
  push {r4-r7, lr}
  mov r4, r8
  push {r4}
  adds r3, r0, r3              // end of src
  mov r8, r3
  ldr r3, =(PIO_DVI_MAX_W * 4) // lane 1, in bytes
  ldr r7, =(PIO_DVI_MAX_W * 8) // lane 2
  cmp r0, r8
  beq 2f

1:
  .rept 4
  ldrb r4, [r0]
  adds r0, #1
  lsls r4, r4, #4
  add r4, r2
  ldm r4, {r4, r5, r6}
  str r4, [r1]
  str r5, [r1, r3]
  str r6, [r1, r7]
  adds r1, #4
  .endr
  cmp r0, r8
  bne 1b

2:
  pop {r4}
  mov r8, r4
  pop {r4-r7, pc}
  .ltorg
  .size pio_dvi_encode_row, . - pio_dvi_encode_row

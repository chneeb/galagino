/*
 * convert.S - big endian RGB565 pixels to 8-bit palette indices (Thumb-1)
 *
 * int convert_run(const uint16_t *src, uint8_t *dst, int n,
 *                 const uint8_t *lut, uint32_t stop);
 *
 * The table is indexed by the pixel minus blue's lowest bit (15 bits: low
 * byte as is, bits 9-15 moved down one). Converts n pixels (a multiple of
 * 4), or stops at the first one whose entry is `stop` (not written).
 * Returns the number converted. ~13 cycles a pixel.
 */
    .syntax unified
    .thumb
    .section .time_critical.convert_run, "ax"
    .global convert_run
    .type convert_run, %function
    .thumb_func
convert_run:
    push {r4-r7, lr}
    ldr r6, [sp, #20]           @ stop
    mov r12, r1                 @ dst at the start
    adds r2, r1, r2             @ dst end
    cmp r1, r2
    beq 9f
1:
    .irp k, 0, 1, 2, 3
    ldrh r4, [r0, #2*\k]
    uxtb r5, r4
    lsrs r4, r4, #9
    lsls r4, r4, #8
    adds r4, r4, r5
    ldrb r4, [r3, r4]
    cmp r4, r6
    beq .Lstop\k
    strb r4, [r1, #\k]
    .endr
    adds r0, #8
    adds r1, #4
    cmp r1, r2
    bne 1b
9:
    mov r2, r12
    subs r0, r1, r2
    pop {r4-r7, pc}

.Lstop0:
    movs r4, #0
    b .Lout
.Lstop1:
    movs r4, #1
    b .Lout
.Lstop2:
    movs r4, #2
    b .Lout
.Lstop3:
    movs r4, #3
.Lout:
    mov r2, r12
    subs r0, r1, r2
    adds r0, r0, r4
    pop {r4-r7, pc}

    .size convert_run, . - convert_run

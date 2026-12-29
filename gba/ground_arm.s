@ The ground's two sample loops (ground.cpp: line and line_pairs) in ARM, in IWRAM. They draw
@ the same pixels as the C, which the PC build runs.
@
@ Each takes r0: a ground_line_args (ground.cpp):
@   0 fb, 4 u, 8 v, 12 du, 16 dv, 20 a, 24 b, 28 cmap, 32 grid, 36 ybuf, 40 near, 44 w
@ u, v: the first sample, in cells, Q16; du, dv: a sample's step. The row of height byte h is
@ (a - h b) >> 12. The grid is 512 cells a side, a halfword each: colour | height << 8.
@
@ Registers in the loops: r1 u, r2 v, r3 du, r4 dv, r5 a, r6 b, r7 cmap, r8 grid, r9 the next
@ ybuf byte, r10 the end of ybuf; r0, r11, r12, lr scratch. [sp] holds fb less twice ybuf's
@ address, so a column's pixel is [sp] + 2 r9 less a constant; [sp, #4] near and [sp, #8] w.
@
@ A pixel the BSP drew is drawn over if its cell's near_w byte, less 1, is w or less (put() in ground.cpp).
@ The byte is at near + (its column's ybuf address >> 2) + (its row >> 2) * 32.

    .section .iwram_draw, "ax", %progbits
    .arm
    .align  2

@ One sample of line: the cell, its row, and a branch to draw if it is above the column's top.
.macro SAMPLE draw
    mov     r11, r2, asr #16
    mov     r12, r1, asr #16
    add     r12, r12, r11, lsl #9
    mov     r12, r12, lsl #1
    ldrh    r12, [r8, r12]          @ cell
    ldrb    r11, [r9], #1           @ top
    mov     lr, r12, lsr #8
    mul     lr, r6, lr              @ h b (the height is the multiplier: one cycle)
    sub     lr, r5, lr              @ the row, Q12
    cmp     r11, lr, asr #12
    bgt     \draw
.endm

@ Draw a column from its top up to the sample's row, where the screen is still 0 or farther. In: r11 the
@ top, lr the row (Q12), r12 the cell.
.macro DRAW next
    movs    lr, lr, asr #12
    movmi   lr, #0
    strb    lr, [r9, #-1]           @ the column's new top
    and     r12, r12, #255
    ldrb    r12, [r7, r12]          @ through the colormap
    ldr     r0, [sp]
    orr     r12, r12, r12, lsl #8   @ the pixel pair
    add     r0, r0, r9, lsl #1      @ the column, row 0
    add     r0, r0, r11, lsl #8
    sub     r0, r0, r11, lsl #4     @ + top * 240: the row below the first to draw
    subs    r11, r11, lr            @ rows to draw: none if the top was row 0 already
    ble     \next
1:  ldrh    lr, [r0, #-240]!
    cmp     lr, #0
    bne     3f
    strh    r12, [r0]
    subs    r11, r11, #1
    bne     1b
    b       \next
3:  push    {r1-r4}                 @ the BSP's: the rows from here on, looking at each
    ldr     r3, [sp, #20]           @ near
    sub     r2, r9, #1
    add     r2, r3, r2, lsr #2      @ its bytes' column
    ldr     r3, [sp, #24]           @ w
    ldrb    r1, [r9, #-1]           @ the row: the new top + rows left - 1
    add     r1, r1, r11
    sub     r1, r1, #1
4:  cmp     lr, #0
    movne   r4, r1, lsr #2
    ldrneb  r4, [r2, r4, lsl #5]
    subne   r4, r4, #1              @ 0, always nearer, wraps
    cmpne   r4, r3
    strlsh  r12, [r0]               @ undrawn, or farther
    sub     r1, r1, #1
    subs    r11, r11, #1
    ldrneh  lr, [r0, #-240]!
    bne     4b
    pop     {r1-r4}
    b       \next
.endm

    .global ground_line_arm
    .type   ground_line_arm, %function
ground_line_arm:
    push    {r4-r11, lr}
    add     r11, r0, #40
    ldmia   r11, {r11, r12}
    ldmia   r0, {r0-r9}
    add     r10, r9, #120
    sub     r0, r0, r9, lsl #1
    sub     r0, r0, #2              @ ybuf's pointer is one past the column when it draws
    push    {r0, r11, r12}
.Lline:                             @ two columns a pass
    SAMPLE  .Ldraw0
.Lnext0:
    add     r1, r1, r3
    add     r2, r2, r4
    SAMPLE  .Ldraw1
.Lnext1:
    add     r1, r1, r3
    add     r2, r2, r4
    cmp     r9, r10
    bne     .Lline
    add     sp, sp, #12
    pop     {r4-r11, lr}
    bx      lr
.Ldraw0:
.Ldraw1:
    DRAW    .Lback

@ Back to the pass, after the first column of its two or the second: ybuf is word aligned, so the
@ pointer is odd after the first.
.Lback:
    tst     r9, #1
    bne     .Lnext0
    b       .Lnext1
    .size   ground_line_arm, . - ground_line_arm

@ line_pairs: a sample for each pair of columns, drawn a word at a time. ybuf here is a byte a pair,
@ the lower of its two tops (ground.cpp's pair_tops), which ends where its address is a multiple of 64; near
@ is for it, and 48 tops: ybuf less twice pair_tops' address, each column's top before these lines.
@
@ Most of what comes up is behind a building, and draws nothing. So how near the BSP is comes first, a byte
@ for four rows: where it is nearer all the way, or not there (0), only pixels still 0 are drawn, and the colour
@ waits till there is one. r10 holds w here.
@ [sp] fb less four of pair_tops' address, #4 near, #8 tops, #12 the cell, #16 the pair's top.
    .global ground_pairs_arm
    .type   ground_pairs_arm, %function
ground_pairs_arm:
    push    {r4-r11, lr}
    add     r11, r0, #40
    ldmia   r11, {r10, r11, lr}
    ldmia   r0, {r0-r9}
    sub     sp, sp, #8
    sub     r0, r0, r9, lsl #2
    sub     r0, r0, #4              @ the pointer is one past the pair when it draws
    push    {r0, r10, lr}
    mov     r10, r11
.Lpair:
    mov     r11, r2, asr #16
    mov     r12, r1, asr #16
    add     r12, r12, r11, lsl #9
    mov     r12, r12, lsl #1
    ldrh    r12, [r8, r12]          @ cell
    ldrb    r11, [r9], #1           @ the lower top
    mov     lr, r12, lsr #8
    mul     lr, r6, lr
    sub     lr, r5, lr              @ the row, Q12
    cmp     r11, lr, asr #12
    ble     .Lpnext
    movs    lr, lr, asr #12
    movmi   lr, #0
    cmp     r11, lr                 @ none to draw if the top was row 0 already
    ble     .Lpnext
    strb    lr, [r9, #-1]
    str     r12, [sp, #12]
    str     r11, [sp, #16]
    ldr     r12, [sp, #4]
    sub     r0, r9, #1
    add     r0, r12, r0, lsr #1     @ near's column
    sub     r11, r11, #1
    mov     r11, r11, lsr #2
1:  ldrb    r12, [r0, r11, lsl #5]
    sub     r12, r12, #1            @ 0, always nearer, wraps
    cmp     r12, r10
    bls     .Lpfar
    sub     r11, r11, #1
    cmp     r11, lr, lsr #2
    bge     1b
    ldr     r11, [sp, #16]
    ldr     r0, [sp]
    add     r0, r0, r9, lsl #2
    add     r0, r0, r11, lsl #8
    sub     r0, r0, r11, lsl #4     @ + top * 240: the row below the first to draw
    sub     r11, r11, lr            @ rows to draw
2:  ldr     lr, [r0, #-240]!
    tst     lr, #0xFF
    tstne   lr, #0xFF0000
    beq     3f
    subs    r11, r11, #1
    bne     2b
.Lpnext:
    add     r1, r1, r3
    add     r2, r2, r4
    tst     r9, #63
    bne     .Lpair
    add     sp, sp, #20
    pop     {r4-r11, lr}
    bx      lr

.macro COLOUR cell
    ldr     r12, [sp, #\cell]
    and     r12, r12, #255
    ldrb    r12, [r7, r12]          @ through the colormap
    orr     r12, r12, r12, lsl #8
    orr     r12, r12, r12, lsl #16  @ two pixel pairs
.endm

3:  COLOUR  12                      @ a pixel to draw, and so perhaps more: from here on with the colour
4:  cmp     lr, #0
    streq   r12, [r0]
    bne     6f
5:  subs    r11, r11, #1
    ldrne   lr, [r0, #-240]!
    bne     4b
    b       .Lpnext
6:  tst     lr, #0xFF
    streqh  r12, [r0]
    tst     lr, #0xFF0000
    streqh  r12, [r0, #2]
    b       5b

.Lpfar:                             @ the BSP is farther somewhere: each row by its own
    push    {r1-r6}
    mov     r2, r0
    ldr     r1, [sp, #40]           @ the row + 1
    ldr     r3, [sp, #32]
    add     r3, r3, r9, lsl #1
    ldrb    r4, [r3, #-2]           @ the columns' tops
    ldrb    r5, [r3, #-1]
    COLOUR  36
    ldr     r0, [sp, #24]
    add     r0, r0, r9, lsl #2
    add     r0, r0, r1, lsl #8
    sub     r0, r0, r1, lsl #4
    sub     r11, r1, lr
7:  ldr     lr, [r0, #-240]!
    sub     r6, r1, #1
    mov     r6, r6, lsr #2
    ldrb    r6, [r2, r6, lsl #5]
    sub     r6, r6, #1
    cmp     r6, r10
    movls   r6, r1
    movhi   r6, #255                @ the BSP is nearer: under no column's top
    tst     lr, #0xFF               @ each column, if it is 0 (ls: Z), or the BSP's, the row over
    cmpne   r6, r4                  @ the column's top, and farther
    strlsh  r12, [r0]
    tst     lr, #0xFF0000
    cmpne   r6, r5
    strlsh  r12, [r0, #2]
    sub     r1, r1, #1
    subs    r11, r11, #1
    bne     7b
    pop     {r1-r6}
    b       .Lpnext
    .size   ground_pairs_arm, . - ground_pairs_arm

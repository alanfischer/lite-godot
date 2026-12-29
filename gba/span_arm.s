@ A face's rows on screen, in ARM: cover_rows, draw_run, draw_span and draw_span_affine in render.cpp,
@ pixel for pixel, for a face in perspective or affine and with one colour map. render.cpp keeps the C
@ for the other machines, and for the sky, fog and the rows ground can be nearer in.
@
@ void rows_arm(active_face *, int y, int ye): what nothing nearer covers of rows y to ye, between the
@   face's edges there; marks it covered. The face is set up (ready), and y < ye.
@ void span_arm(active_face *, int y, int x0, int x1): pixels x0 to x1 of row y alone, x0 < x1.
@
@ Both are one loop. A row's runs still to be drawn (scanline) are cut by the face's edges, and each piece
@ drawn: affine, or all at one depth (a floor's row), as one line of texels; else in segments of 16
@ pixels, exact at the ends of each:
@   1. at each boundary, 1/q (recip(): table, interpolation, shift), then u and v by it, as tex_coord()
@   2. the pixels, a segment at a time
@ Boundary k is at x0 + 16 k, and the last at x1. Values step by wrapping adds, as lin() does.
@
@ active_face, as render.cpp lays it out (static_asserts there keep these in step):
    .equ F_MODE, 5
    .equ F_AU, 8            @ au, bu, cu; av, bv, cv; duv
    .equ F_AV, 20
    .equ F_DUV, 32
    .equ F_QA, 36           @ qa, qb, qc; ua, ub, uc; va, vb, vc
    .equ F_USHIFT, 72
    .equ F_VSHIFT, 76
    .equ F_TEX, 80
    .equ F_CMAP, 84
@ span_globals, in render.cpp: where fb is; lines; edges; recip_tab less 256 entries; inv_len and 16
@ entries; where lines_left is; draw_span_c
    .equ G_LEFT, 20
    .equ G_SLOW, 24
@ scanline: n, 12 starts, 12 ends; bytes
    .equ LINE, 25
    .equ GAPS, 12
    .equ FULL, 0xFF
@ The stack frame, below the saved registers. In affine, from 0: bu, bv, au, av.
    .equ S_STATE, 0         @ in perspective, r8 to r11 while a piece is drawn
    .equ S_DST, 16          @ and where it goes, and its pixels
    .equ S_N, 20
    .equ S_TEX, 24          @ tex, cmap, the texel row mask, inv_len: from S_DST on, read in one go
    .equ S_INV, 36
    .equ S_ENDS, 40         @ q, Pu, Pv at x1
    .equ S_GRAD, 52         @ the face's qa
    .equ S_EDGES, 56        @ edges, and one
    .equ S_RECIP, 60
    .equ S_SHIFTS, 64       @ 29 less ushift; the same of vshift, << 8
    .equ S_UV, 68           @ affine: r12, lr while a row of many runs is cut
    .equ S_CUT, 76          @ that row's r5, r7, r12, lr while a piece is drawn
    .equ S_BUF, 92          @ u, v at each boundary, 9 at most
    .equ S_SIZE, 164
@ r11: the rows left << 16; how many rows are now full; and
    .equ MANY, 0x8000       @ this row has many runs
    .equ PERSP, 0x4000

@ A byte written to mode 4's VRAM goes to both pixels of its pair. 24 bytes of code.
.macro PIXEL uv, duv, tex, cmap, mask, dst, t
    and     \t, \mask, \uv, lsr #4
    orr     \t, \t, \uv, lsr #26
    ldrb    \t, [\tex, \t]
    ldrb    \t, [\cmap, \t]
    strb    \t, [\dst], #2
    add     \uv, \uv, \duv
.endm

@ norm_shift(): x, 1 to 2^31, shifted up by n into [2^30, 2^31)
.macro NORM x, n
    mov     \n, #0
    cmp     \x, #0x8000
    movlo   \x, \x, lsl #16
    movlo   \n, #16
    cmp     \x, #0x800000
    movlo   \x, \x, lsl #8
    addlo   \n, \n, #8
    cmp     \x, #0x8000000
    movlo   \x, \x, lsl #4
    addlo   \n, \n, #4
    cmp     \x, #0x20000000
    movlo   \x, \x, lsl #2
    addlo   \n, \n, #2
    cmp     \x, #0x40000000
    movlo   \x, \x, lsl #1
    addlo   \n, \n, #1
.endm

@ This row's piece of the face, r5 to r7, against its one run; to \next if none of it shows.
@ r0 how many runs, r6 scratch
.macro ONE_RUN next, many
    ldrb    r0, [r9], #LINE
    ldrb    r5, [r8], #1
    ldrb    r7, [r8, #159]
    cmp     r0, #1
    bne     \many
    cmp     r5, r7
    beq     \next
    movgt   r0, r5
    movgt   r5, r7
    movgt   r7, r0
    ldrb    r0, [r9, #1 - LINE]
    ldrb    r6, [r9, #1 + GAPS - LINE]
    cmp     r7, r0
    cmphi   r6, r5
    bls     \next
    cmp     r5, r0
    bhi     1f
    mov     r5, r0                  @ its left end goes
    cmp     r7, r6
    strccb  r7, [r9, #1 - LINE]
    bcc     3f
    mov     r7, r6                  @ all of it goes: the row is full
    mov     r0, #FULL
    strb    r0, [r9, #-LINE]
    add     r11, r11, #1
    b       3f
1:
    strb    r5, [r9, #1 + GAPS - LINE]  @ its right end
    cmp     r7, r6
    bcc     2f
    mov     r7, r6
    b       3f
2:  @ or its middle: two runs
    strb    r7, [r9, #2 - LINE]
    strb    r6, [r9, #2 + GAPS - LINE]
    mov     r0, #2
    strb    r0, [r9, #-LINE]
3:
.endm

@ 1/q at a boundary, and u and v there, to lr. x is in r4; \k the shifts; r5, r9, r11 scratch
.macro COORDS k
    mov     r4, r4, lsr #8          @ recip_norm(): the fraction, 14 bits, at the top, so that the
    mov     r4, r4, lsl #18         @ product's high word is it >> 14
    sub     r9, r5, r9
    umull   r9, r11, r4, r9
    sub     r5, r5, r11             @ r
    smull   r11, r4, r5, r6
    mov     r4, r4, asr \k          @ u: the high word, shifted
    smull   r11, r9, r5, r10
    mov     r5, \k, lsr #8
    mov     r9, r9, asr r5          @ v
    stmia   lr!, {r4, r9}
.endm

    .section .iwram.span_arm, "ax", %progbits
    .arm
    .align 2
    .global rows_arm
    .type rows_arm, %function
    .global span_arm
    .type span_arm, %function
span_arm:
    push    {r4-r11, lr}
    sub     sp, sp, #S_SIZE
    mov     r5, r2
    mov     r7, r3
    mov     r11, #0
    b       1f
rows_arm:
    push    {r4-r11, lr}
    sub     sp, sp, #S_SIZE
    sub     r11, r2, r1
    mov     r11, r11, lsl #16
    mov     r7, #0
1:
    ldr     r12, =span_globals
    ldmia   r12, {r2, r3, r4, r6, r8}
    ldr     r2, [r2]
    add     r9, r1, r1, lsl #2      @ r9 the row's scanline, r8 its left edge, both stepped as they are
    add     r9, r9, r9, lsl #2      @ read; r10 the row before it, on screen
    add     r9, r3, r9
    rsb     r10, r1, r1, lsl #4
    add     r10, r2, r10, lsl #4
    sub     r10, r10, #240
    str     r8, [sp, #S_INV]
    add     r8, r4, r1
    ldr     r2, [r0, #F_TEX]
    ldr     r3, [r0, #F_CMAP]
    add     r12, r4, #1
    mov     r4, #0xFC0
    add     lr, sp, #S_TEX
    stmia   lr, {r2, r3, r4}
    ldrb    lr, [r0, #F_MODE]
    tst     lr, #1
    beq     2f
@ affine: r1 duv, r2 tex, r3 cmap, r4 mask; r12, lr u and v at the start of the row before
    sub     r1, r1, #1
    add     lr, r0, #F_AV
    ldmia   lr, {r6, r12, lr}
    str     r6, [sp, #12]
    str     r12, [sp, #4]
    mla     lr, r12, r1, lr
    add     r12, r0, #F_AU
    ldmia   r12, {r6, r12}
    str     r6, [sp, #8]
    str     r12, [sp]
    ldr     r6, [r0, #F_AU + 8]
    mla     r6, r12, r1, r6
    ldr     r1, [r0, #F_DUV]
    cmp     r7, #0
    beq     3f
    add     r12, r6, r12            @ span_arm's row
    ldr     r0, [sp, #4]
    add     lr, lr, r0
    add     r10, r10, #240
    b       .Laffine
3:
    mov     r12, r6
    b       .Lnext_affine
2:  @ perspective
    orr     r11, r11, #PERSP
    str     r12, [sp, #S_EDGES]
    str     r6, [sp, #S_RECIP]
    ldr     r2, [r0, #F_USHIFT]
    ldr     r3, [r0, #F_VSHIFT]
    rsb     r2, r2, #29
    rsb     r3, r3, #29
    add     r2, r2, r3, lsl #8
    str     r2, [sp, #S_SHIFTS]
    add     r0, r0, #F_QA
    str     r0, [sp, #S_GRAD]
    cmp     r7, #0
    beq     .Lnext_persp
    add     r8, r8, #1
    add     r10, r10, #240
    b       .Lpersp

@ --- affine ------------------------------------------------------------------------------
.Lnext_affine:
    subs    r11, r11, #1 << 16
    blo     .Ldone
    ldmia   sp, {r5, r6}
    add     r12, r12, r5
    add     lr, lr, r6
    add     r10, r10, #240
    ONE_RUN .Lnext_affine, .Lmany
.Laffine:
    ldr     r6, [sp, #8]            @ pack_uv() of u and v at x0
    mla     r0, r6, r5, r12
    ldr     r6, [sp, #12]
    mla     r6, r5, r6, lr
    sub     r7, r5, r7
    add     r5, r10, r5, lsl #1
    mov     r0, r0, asr #6
    mov     r0, r0, lsl #16
    mov     r6, r6, lsl #10
    orr     r0, r0, r6, lsr #16
.Lline: @ r0 uv, r1 duv, r2 tex, r3 cmap, r4 mask, r5 dst, r7 less the pixels: first the odd ones
    and     r6, r7, #15
    add     r6, r6, r6, lsl #1
    add     pc, pc, r6, lsl #3
    nop
1:
    .rept 16
    PIXEL   r0, r1, r2, r3, r4, r5, r6
    .endr
    adds    r7, r7, #16
    bmi     1b
    tst     r11, #MANY | PERSP
    beq     .Lnext_affine
    tst     r11, #MANY
    bne     .Lmore
@ --- in perspective ----------------------------------------------------------------------
.Lnext_persp:
    subs    r11, r11, #1 << 16
    blo     .Ldone
    add     r10, r10, #240
    ONE_RUN .Lnext_persp, .Lmany
.Lpersp:
    add     r12, r10, r5, lsl #1
    sub     lr, r7, r5              @ n
    stmia   sp, {r8-r12, lr}
    ldr     r12, [sp, #S_GRAD]
    ldr     r0, [sp, #S_EDGES]
    sub     r7, r8, r0              @ y
    ldmia   r12, {r0-r4, r6, r8-r10}
    mla     r2, r0, r5, r2          @ q, Pu, Pv at x0
    mla     r2, r1, r7, r2
    mla     r6, r3, r5, r6
    mla     r6, r4, r7, r6
    mla     r10, r8, r5, r10
    mla     r10, r9, r7, r10
    cmp     r0, #0                  @ one depth all along (a floor's row): one divide does
    beq     .Llevel
    mla     r1, r0, lr, r2          @ and at x1
    mla     r4, r3, lr, r6
    mla     r9, r8, lr, r10
    add     r12, sp, #S_ENDS
    stmia   r12, {r1, r4, r9}
    @ The shift that normalises the nearer end's q: no boundary's q is greater, and one too far
    @ off for it takes .Lfarther.
    cmp     r2, #1
    cmpge   r1, #1
    blt     .Lslow
    cmp     r2, r1
    movge   r11, r2
    movlt   r11, r1
    NORM    r11, r12
    ldr     r7, [sp, #S_SHIFTS]     @ of u and v: sh - extra - 32
    sub     r7, r7, r12
    sub     r7, r7, r12, lsl #8
    tst     r7, #0x80
    tsteq   r7, #0x8000
    bne     .Lslow
    ldr     r1, [sp, #S_RECIP]
    sub     lr, lr, #1
    mov     lr, lr, lsr #4
    orr     r12, r12, lr, lsl #8
    add     lr, sp, #S_BUF
@ r2 q, r6 Pu, r10 Pv; r0, r3, r8 what they step by a pixel; r12 its shift, and the boundaries before
@ the last but one << 8; r7 the shifts; r1 recip_tab; lr out
1:
    mov     r4, r2, lsl r12
    cmp     r4, #0x40000000
    blo     .Lfarther
    mov     r5, r4, lsr #22
    add     r5, r1, r5, lsl #2
    ldmia   r5, {r5, r9}
    COORDS  r7
2:
    add     r2, r2, r0, lsl #4
    add     r6, r6, r3, lsl #4
    add     r10, r10, r8, lsl #4
    subs    r12, r12, #1 << 8
    bpl     1b
    addcc   r5, sp, #S_ENDS         @ the last, once
    ldmccia r5, {r2, r6, r10}
    bcc     1b

@ The pixels. r0 uv, r1 duv, r2 dst, r3 pixels left, r4 tex, r5 cmap, r6 mask, r7 inv_len and 16
@ entries, r8 the boundaries, r10, r11 u, v at the segment's start and r12, lr at its end
    add     r8, sp, #S_DST
    ldmia   r8, {r2-r7}
    add     r8, sp, #S_BUF
    ldmia   r8!, {r10, r11}
3:
    ldmia   r8!, {r12, lr}
    mov     r0, r11, lsl #10        @ pack_uv()
    mov     r9, r10, asr #6
    mov     r0, r0, lsr #16
    orr     r0, r0, r9, lsl #16
    sub     r10, r12, r10
    sub     r11, lr, r11
    subs    r3, r3, #16
    blt     5f
    mov     r10, r10, asr #10       @ a whole segment: pack_step() of a 16th
    mov     r11, r11, asr #10
    add     r1, r11, r10, lsl #16
4:
    .rept 16
    PIXEL   r0, r1, r4, r5, r6, r2, r9
    .endr
    cmp     r3, #0
    mov     r10, r12
    mov     r11, lr
    bgt     3b
.Ldrawn:
    ldmia   sp, {r8-r11}
    tst     r11, #MANY
    beq     .Lnext_persp
    b       .Lmore

5:  @ the last, a short one: pack_step() of d * inv_len >> 16; into the body at pixel 16 - n
    ldr     r9, [r7, r3, lsl #2]
    smull   r1, r10, r9, r10
    mov     r1, r1, lsr #22
    orr     r10, r1, r10, lsl #10
    smull   r1, r11, r9, r11
    mov     r1, r1, lsr #22
    orr     r11, r1, r11, lsl #10
    add     r1, r11, r10, lsl #16
    add     r9, r3, r3, lsl #1
    add     r9, r9, #(. + 12 - 4b) / 8
    sub     pc, pc, r9, lsl #3
    .if (. + 4 - 4b) & 7
    .error "the body is not a multiple of 8 bytes back"
    .endif

.Lfarther: @ q needs more of a shift, and u and v less, here alone
    mov     r11, r7
6:
    mov     r4, r4, lsl #1
    sub     r11, r11, #1
    sub     r11, r11, #1 << 8
    cmp     r4, #0x40000000
    blo     6b
    tst     r11, #0x80
    tsteq   r11, #0x8000
    bne     .Lslow
    mov     r5, r4, lsr #22
    add     r5, r1, r5, lsl #2
    ldmia   r5, {r5, r9}
    mov     r1, r11
    COORDS  r1
    ldr     r1, [sp, #S_RECIP]
    b       2b

.Llevel: @ one depth: u and v at x0, and their steps a pixel, by the same 1/q
    cmp     r2, #1
    movlt   r2, #1
    NORM    r2, r12
    ldr     r7, [sp, #S_SHIFTS]
    sub     r7, r7, r12
    sub     r7, r7, r12, lsl #8
    tst     r7, #0x80
    tsteq   r7, #0x8000
    bne     .Lslow
    ldr     r1, [sp, #S_RECIP]
    mov     r4, r2, lsr #22
    add     r4, r1, r4, lsl #2
    ldmia   r4, {r4, r5}
    mov     r2, r2, lsr #8
    mov     r2, r2, lsl #18
    sub     r5, r4, r5
    umull   r5, r9, r2, r5
    sub     r4, r4, r9              @ r
    mov     r9, r7, lsr #8
    smull   r5, r0, r4, r6
    mov     r0, r0, asr r7          @ u
    smull   r5, r2, r4, r10
    mov     r2, r2, asr r9          @ v
    smull   r5, r1, r4, r3
    mov     r1, r1, asr r7          @ du
    smull   r5, r6, r4, r8
    mov     r6, r6, asr r9          @ dv
    mov     r0, r0, asr #6
    mov     r0, r0, lsl #16
    mov     r2, r2, lsl #10
    orr     r0, r0, r2, lsr #16
    mov     r1, r1, asr #6
    mov     r6, r6, asr #6
    add     r1, r6, r1, lsl #16
    rsb     r7, lr, #0
    add     r6, sp, #S_TEX
    ldmia   r6, {r2, r3, r4}
    ldr     r5, [sp, #S_DST]
    ldmia   sp, {r8-r10}
    b       .Lline

.Lslow: @ a shift of under 32, or q not positive: draw_span_c does it. Never seen on the test maps.
    ldmia   sp, {r8-r12, lr}
    ldr     r0, [sp, #S_EDGES]
    sub     r1, r8, r0
    sub     r2, r12, r10
    mov     r2, r2, lsr #1
    add     r3, r2, lr
    ldr     r0, [sp, #S_GRAD]
    sub     r0, r0, #F_QA
    ldr     r12, =span_globals
    ldr     r12, [r12, #G_SLOW]
    mov     lr, pc
    bx      r12
    b       .Ldrawn

@ --- a row of many runs --------------------------------------------------------------------
.Lmany: @ r0 how many, or FULL; r5, r7 the face's edges
    cmp     r0, #FULL
    cmpne   r5, r7
    beq     .Lnext
    movgt   r6, r5
    movgt   r5, r7
    movgt   r7, r6
    add     r6, sp, #S_UV
    stmia   r6, {r12, lr}
    orr     r11, r11, #MANY
    sub     r12, r9, #LINE - 1      @ r12 a run's start, and lr past the last's
    add     lr, r12, r0
.Lrun:
    cmp     r12, lr
    bhs     .Lcut
    ldrb    r6, [r12, #GAPS]
    cmp     r6, r5
    addls   r12, r12, #1
    bls     .Lrun
    ldrb    r0, [r12]
    cmp     r0, r7
    bhs     .Lcut
    str     r5, [sp, #S_CUT]
    str     r7, [sp, #S_CUT + 4]
    cmp     r5, r0
    bhi     3f
    mov     r5, r0
    cmp     r7, r6
    bhs     1f
    strb    r7, [r12]               @ its left end goes, and that is the face's end
    mov     lr, r12
    b       .Lpiece
1:  @ all of it: the runs after it move down
    mov     r7, r6
    sub     lr, lr, #1
    mov     r6, r12
    b       5f
4:
    ldrb    r0, [r6, #GAPS + 1]
    strb    r0, [r6, #GAPS]
    ldrb    r0, [r6, #1]
    strb    r0, [r6], #1
5:
    cmp     r6, lr
    blo     4b
    sub     r0, lr, r9
    adds    r0, r0, #LINE - 1
    moveq   r0, #FULL
    addeq   r11, r11, #1
    strb    r0, [r9, #-LINE]
    b       .Lpiece
3:
    strb    r5, [r12, #GAPS]        @ its right end
    cmp     r7, r6
    movhs   r7, r6
    addhs   r12, r12, #1
    bhs     .Lpiece
    sub     r0, lr, r9              @ or its middle: another run, if there is room, from the face's end
    add     r0, r0, #LINE - 1
    cmp     r0, #GAPS
    movhs   lr, r12
    bhs     .Lpiece
    add     r0, r0, #1
    strb    r0, [r9, #-LINE]
    b       7f
6:
    ldrb    r0, [lr, #-1]
    strb    r0, [lr]
    ldrb    r0, [lr, #GAPS - 1]
    strb    r0, [lr, #GAPS]
    sub     lr, lr, #1
7:
    sub     r0, lr, #1
    cmp     r0, r12
    bhi     6b
    strb    r7, [r12, #1]
    strb    r6, [r12, #GAPS + 1]
    mov     lr, r12
.Lpiece: @ r5 to r7
    str     r12, [sp, #S_CUT + 8]
    str     lr, [sp, #S_CUT + 12]
    tst     r11, #PERSP
    bne     .Lpersp
    ldr     r12, [sp, #S_UV]
    ldr     lr, [sp, #S_UV + 4]
    b       .Laffine
.Lmore:
    add     r0, sp, #S_CUT
    ldmia   r0, {r5, r7, r12, lr}
    b       .Lrun
.Lcut:
    bic     r11, r11, #MANY
    ldr     r12, [sp, #S_UV]
    ldr     lr, [sp, #S_UV + 4]
.Lnext:
    tst     r11, #PERSP
    beq     .Lnext_affine
    b       .Lnext_persp

.Ldone:
    mov     r0, r11, lsl #18
    mov     r0, r0, lsr #18
    ldr     r1, =span_globals
    ldr     r1, [r1, #G_LEFT]
    ldr     r2, [r1]
    sub     r2, r2, r0
    str     r2, [r1]
    add     sp, sp, #S_SIZE
    pop     {r4-r11, lr}
    bx      lr
    .ltorg
    .size rows_arm, . - rows_arm

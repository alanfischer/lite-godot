@ draw_face in render.cpp, in ARM, up to where the face is to be drawn (show_face), bit for bit. render.cpp
@ keeps the C for every other machine.
@
@ void face_arm(int fi, const uint16_t * fv, int n): face fi, or if fv isn't null, a piece of it: its n vertices.
@   1. each vertex in view space and on screen, in the cache (view_vert), transformed if this frame hasn't yet.
@      The face is done with if the first is farther than its gone, or all are outside one plane.
@   2. if any is outside one, the face cut to the view (clip_poly), and what is left on screen
@   3. its bounds, and the first row open under them; its edges, each row's in edges; the first row it shows in
@   4. show_face(face, fv or null if it was cut)
@
@ face_consts, as render.cpp lays it out (static_asserts there keep these in step): the cache's first
@ tag; this frame << 8; two words for here; then, read in order, up from C_VERTS: the map's vertices;
@ three rows of the basis (Q14), each with the camera's own position along it, forward, right (whose
@ second is always 0, and left out) and down; fy, cy, cb, far_z; recip_tab - 256 entries; fy, cy << 16
    .equ C_VERTS, 16
    .equ C_FY, 64
    .equ C_CB, 72
    .equ C_FAR, 76
    .equ C_RECIP, 80
    .equ C_FY_CY16, 84
    .equ C_VH, 92
    .equ C_FACES, 96        @ faces, faceverts, face_gone, sv
    .equ C_SV, 108
    .equ C_LINES, 112
    .equ C_EDGES, 116
    .equ C_POLY, 120        @ polys, and where pv is
    .equ C_PV, 124
    .equ C_TRANSFORM, 128
    .equ C_SHOW, 132
    .equ C_SHAPE, 136       @ face_shape: xmin, ymin, xmax, ymax, ys, ye, y, first, n
    .equ C_YE, 156
    .equ C_FIRST, 164
    .equ C_N, 168
    .equ C_OUT, 80 - C_VERTS @ how far past C_VERTS the planes' numbers end
@ view_vert is x, y, z, then its tag (outside which planes, the frame, the vertex), sx, sy. A slot
@ here is the address of its tag. map::face: firstvert 4, numverts 6, flags 10; 44 bytes.
    .equ NEAR_Z, 4 << 16
    .equ THROUGH, 0xF2
    .equ MAX_POLY, 17
    .equ POLY, 18 * 12      @ a polygon in view space: polys has two
    .equ MAX_ROWS, 160
    .equ COLUMNS, 120
@ scanline: n, 12 starts, 12 ends; bytes
    .equ LINE, 25
    .equ GAPS, 12
    .equ FULL, 0xFF
@ The stack frame, below the saved registers:
    .equ S_FV, 0
    .equ S_N, 4
    .equ S_FACE, 8
    .equ S_GONE, 12
    .equ S_CONSTS, 16       @ while the face is cut: face_consts
    .equ S_CUT, 20          @ where the next polygon goes, the planes, the way back
    .equ S_DIST, 32         @ each vertex's distance to the plane, 64 bits, and the first's again
    .equ S_SIZE, S_DIST + 18 * 8

    .section .iwram.face_arm, "ax", %progbits
    .arm
    .align 2
    .global face_arm
    .type face_arm, %function

@ The next vertex, r7: r12 its slot, r6 its tag but for the planes, r3 the planes it is outside of. To
@ \miss if the cache hasn't got it.
.macro LOOK_UP miss
    ldrh    r7, [r0], #2
    bic     r12, r7, #0xF000        @ 24 bytes for each vertex modulo 4096
    add     r12, r12, r12, lsl #1
    add     r12, r4, r12, lsl #3
    orr     r6, r5, r7, lsl #16
    ldr     r3, [r12]
    eor     r3, r3, r6
    cmp     r3, #0x100
    bhs     \miss
.endm

@ Vertex r7 (Q4) in r10, r11, lr, and its z in r5; r1 on to the next row. r10 and r11 are put by.
.macro DEPTH
    stmdb   r1, {r10, r11}
    ldr     r4, [r1], #4
    add     r7, r7, r7, lsl #1
    add     r7, r4, r7, lsl #2
    ldmia   r7, {r10, r11, lr}
    mov     r10, r10, asr #12
    mov     r11, r11, asr #12
    mov     lr, lr, asr #12
    ldmia   r1!, {r5, r7, r8, r9}
    mul     r5, r10, r5
    mla     r5, r11, r7, r5
    mla     r5, lr, r8, r5
    rsb     r5, r9, r5, asr #2
.endm

@ r3, r4, r5 (x, y, z) on screen, in r7, r8: project(). 1/z as recip() has it, but z is 2^17 or more, so that
@ the shifts below 2^15 never are, and x / z is in the high word of its product. \table recip_tab - 256
@ entries, r1 where fy, cy << 16 are; r9 to r11, lr scratch
.macro PROJECT table
    mov     r7, r5
    mov     r8, #13                 @ sh - 48
    cmp     r7, #0x800000
    movlo   r7, r7, lsl #8
    sublo   r8, r8, #8
    cmp     r7, #0x8000000
    movlo   r7, r7, lsl #4
    sublo   r8, r8, #4
    cmp     r7, #0x20000000
    movlo   r7, r7, lsl #2
    sublo   r8, r8, #2
    cmp     r7, #0x40000000
    movlo   r7, r7, lsl #1
    sublo   r8, r8, #1
    mov     r10, r7, lsr #22
    add     r9, \table, r10, lsl #2
    ldmia   r9, {r9, r10}
    mov     r7, r7, lsr #8          @ the fraction, 14 bits, at the top: the product's high word is it >> 14
    mov     r7, r7, lsl #18
    sub     r10, r9, r10
    umull   lr, r11, r7, r10
    sub     r9, r9, r11             @ 1/z
    smull   lr, r11, r9, r3
    mov     r7, r11, asr r8
    rsb     r7, r7, r7, lsl #4
    mov     r7, r7, lsl #2
    add     r7, r7, #60 << 16       @ sx
    smull   lr, r11, r9, r4
    mov     r11, r11, asr r8
    ldmia   r1, {r9, r10}
    mla     r8, r11, r9, r10        @ sy
.endm

face_arm:
    push    {r4-r11, lr}
    ldr     r3, =face_at
    ldr     r3, [r3]
    add     r4, r3, #C_FACES
    ldmia   r4, {r4, r5, r6, r10}
    add     r7, r0, r0, lsl #2
    add     r7, r0, r7, lsl #1
    add     r7, r4, r7, lsl #2      @ the face
    ldrb    r8, [r6, r0]            @ its gone
    cmp     r1, #0
    ldreq   r9, [r7, #4]            @ firstvert, numverts
    moveq   r2, r9, lsr #16
    moveq   r9, r9, lsl #16
    addeq   r1, r5, r9, lsr #15
    sub     sp, sp, #S_SIZE
    stmia   sp, {r1, r2, r7, r8}
    mov     r0, r1

@ --- its vertices ------------------------------------------------------------------------
@ r0 fv, r1 face_consts' vertices, r4 the cache's first tag, r5 the frame << 8, r10 sv, r11 outside which
@ planes all are, and r2: the vertices left after this one << 24, outside which planes any is
    sub     r2, r2, #1
    mov     r2, r2, lsl #24
    ldmia   r3, {r4, r5}
    add     r1, r3, #C_VERTS
    mvn     r11, #0
    LOOK_UP .Lfirst_miss
    ldr     r7, [r12, #-4]          @ the first, against gone, both in 16 map units
    ldr     r8, [sp, #S_GONE]
    cmp     r8, r7, asr #20
    blt     .Lout
    b       2f
1:
    LOOK_UP .Lmiss
2:
    cmp     r3, #0
    ldmeqib r12, {r7, r8}
    stmeqia r10, {r7, r8}
.Lvertex_done: @ r3: outside which planes this one is
    add     r10, r10, #8
    orr     r2, r2, r3
    and     r11, r11, r3
    subs    r2, r2, #1 << 24
    bhs     1b
    tst     r11, #0xFF
    bne     .Lout                   @ they are all outside one plane
    tst     r2, #0xFF
    bne     .Lclip
    sub     r12, r1, #C_VERTS

@ --- its bounds, and is there anything open under them -----------------------------------------
.Lshape: @ r12 face_consts
    ldr     r0, [r12, #C_SV]
    ldr     r1, [sp, #S_N]
    ldmia   r0!, {r4, r5}           @ r4, r5 the least x, y and r6, r7 the most
    mov     r6, r4
    mov     r7, r5
    sub     r2, r0, #8
    add     r2, r2, r1, lsl #3
    stmia   r2, {r4, r5}            @ the first again, for the edges
1:
    ldmia   r0!, {r8, r9}
    cmp     r8, r4
    movlt   r4, r8
    cmp     r8, r6
    movgt   r6, r8
    cmp     r9, r5
    movlt   r5, r9
    cmp     r9, r7
    movgt   r7, r9
    cmp     r0, r2
    bne     1b
    mov     r3, #0x8000
    sub     r3, r3, #1
    add     r8, r5, r3              @ r8, r9 its rows: those whose middles are in it
    movs    r8, r8, asr #16
    movmi   r8, #0
    add     r9, r7, r3
    mov     r9, r9, asr #16
    ldr     r0, [r12, #C_VH]
    cmp     r9, r0
    movgt   r9, r0
    cmp     r8, r9
    bge     .Lout
    add     r0, r4, r3              @ and if it has any columns
    add     r1, r6, r3
    mov     r0, r0, asr #16
    cmp     r0, r1, asr #16
    bge     .Lout
    mov     r0, r4, asr #16         @ first_open_row(): r0, r1 the columns, r10 the scanline, r11 the row
    sub     r0, r0, #1
    mov     r1, r6, asr #16
    add     r1, r1, #2
    ldr     r2, [r12, #C_LINES]
    add     r10, r8, r8, lsl #2
    add     r10, r10, r10, lsl #2
    add     r10, r2, r10
    mov     r11, r8
2:
    ldrb    r2, [r10], #LINE
    cmp     r2, #1
    bne     4f
    ldrb    r3, [r10, #1 + GAPS - LINE]
    cmp     r3, r0
    ble     3f
    ldrb    r3, [r10, #1 - LINE]
    cmp     r3, r1
    blt     7f
3:
    add     r11, r11, #1
    cmp     r11, r9
    blo     2b
.Lout:
    add     sp, sp, #S_SIZE
    pop     {r4-r11, lr}
    bx      lr
4:  @ many runs, or none
    cmp     r2, #FULL
    beq     3b
    sub     lr, r10, #LINE - 1
5:
    ldrb    r3, [lr, #GAPS]
    cmp     r3, r0
    bgt     6f
    add     lr, lr, #1
    subs    r2, r2, #1
    bne     5b
    b       3b
6:
    ldrb    r3, [lr]
    cmp     r3, r1
    bge     3b
7:
    add     lr, r12, #C_SHAPE
    stmia   lr, {r4-r9, r11}

@ --- its edges: face_edges() ---------------------------------------------------------------
@ For each row, the first pixel column at or right of the edge, 0 to 120, in edges[0] for an edge that goes
@ down and edges[1] for one that goes up. r0 sv, r1 edges left, r2 edges, r3 face_consts; r4, r5 the edge's
@ top, r6, r7 its bottom
    mov     r3, r12
    ldr     r0, [r3, #C_SV]
    ldr     r1, [sp, #S_N]
    ldr     r2, [r3, #C_EDGES]
.Ledge1:
    ldmia   r0, {r4, r5, r6, r7}
    add     r0, r0, #8
    mov     r12, r2
    cmp     r5, r7
    beq     .Ledge8
    addgt   r12, r2, #MAX_ROWS
    movgt   r8, r4
    movgt   r4, r6
    movgt   r6, r8
    movgt   r8, r5
    movgt   r5, r7
    movgt   r7, r8
    ldr     r10, [r3, #C_VH]
    add     r8, r5, #0x8000         @ its rows: (y + 32767) >> 16
    sub     r8, r8, #1
    movs    r8, r8, asr #16
    movmi   r8, #0
    add     r9, r7, #0x8000
    sub     r9, r9, #1
    mov     r9, r9, asr #16
    cmp     r9, r10
    movgt   r9, r10
    subs    r9, r9, r8
    ble     .Ledge8
    add     r12, r12, r8            @ where they go
    sub     r7, r7, r5
    sub     r6, r6, r4
    rsb     r5, r5, r8, lsl #16
    add     r5, r5, #0x8000         @ from the top to the first row's middle
    @ 1 / r7, as recip()
    mov     r8, #13                 @ sh - 48
    cmp     r7, #0x8000
    movlo   r7, r7, lsl #16
    sublo   r8, r8, #16
    cmp     r7, #0x800000
    movlo   r7, r7, lsl #8
    sublo   r8, r8, #8
    cmp     r7, #0x8000000
    movlo   r7, r7, lsl #4
    sublo   r8, r8, #4
    cmp     r7, #0x20000000
    movlo   r7, r7, lsl #2
    sublo   r8, r8, #2
    cmp     r7, #0x40000000
    movlo   r7, r7, lsl #1
    sublo   r8, r8, #1
    ldr     r10, [r3, #C_RECIP]
    mov     r11, r7, lsr #22
    add     r10, r10, r11, lsl #2
    ldmia   r10, {r10, r11}
    mov     r7, r7, lsr #8          @ the fraction, at the top, as in PROJECT
    mov     r7, r7, lsl #18
    sub     r11, r10, r11
    umull   lr, r11, r7, r11
    sub     r10, r10, r11
    smull   lr, r11, r10, r6        @ the slope, columns a row (Q16): this >> (sh - 16)
    cmp     r8, #0
    blt     .Ledge5
    mov     r6, r11, asr r8
    smull   lr, r11, r6, r5
.Ledge2:
    mov     lr, lr, lsr #16
    orr     lr, lr, r11, lsl #16
    add     r4, r4, lr              @ the column at the first row's middle
    add     r4, r4, #0x8000
    sub     r4, r4, #1
.Ledge3:
    mov     lr, r4, asr #16
    cmp     lr, #COLUMNS
    bhi     .Ledge7
.Ledge4:
    strb    lr, [r12], #1
    add     r4, r4, r6
    subs    r9, r9, #1
    bne     .Ledge3
.Ledge8:
    subs    r1, r1, #1
    bne     .Ledge1

@ --- the first row it shows in, then show_face() -------------------------------------------------------
    add     r0, r3, #C_YE
    ldmia   r0, {r1, r2}            @ ye; y, the first open
    ldr     r4, [r3, #C_LINES]
    add     r5, r2, r2, lsl #2
    add     r5, r5, r5, lsl #2
    add     r4, r4, r5
    ldr     r5, [r3, #C_EDGES]
    add     r5, r5, r2
1:
    ldrb    r6, [r4], #LINE
    ldrb    r7, [r5], #1
    ldrb    r8, [r5, #MAX_ROWS - 1]
    cmp     r7, r8
    beq     2f
    movgt   r9, r7
    movgt   r7, r8
    movgt   r8, r9
    cmp     r6, #1
    bne     3f
    ldrb    r9, [r4, #1 + GAPS - LINE]
    cmp     r9, r7
    bls     2f
    ldrb    r9, [r4, #1 - LINE]
    cmp     r9, r8
    blo     6f
2:
    add     r2, r2, #1
    cmp     r2, r1
    blo     1b
    ldr     r0, [sp, #S_FACE]       @ in none: but show_face keeps a face that is seen through as it is
    ldrh    r0, [r0, #10]
    tst     r0, #THROUGH
    beq     .Lout
    b       6f
3:
    cmp     r6, #FULL
    beq     2b
    sub     lr, r4, #LINE - 1
4:
    ldrb    r9, [lr, #GAPS]
    cmp     r9, r7
    bhi     5f
    add     lr, lr, #1
    subs    r6, r6, #1
    bne     4b
    b       2b
5:
    ldrb    r9, [lr]
    cmp     r9, r8
    bhs     2b
6:
    str     r2, [r3, #C_FIRST]
    ldmia   sp, {r1, r2}
    ldr     r0, [sp, #S_FACE]
    str     r2, [r3, #C_N]
    ldr     r12, [r3, #C_SHOW]
    add     sp, sp, #S_SIZE
    pop     {r4-r11, lr}
    bx      r12

.Ledge5:  @ under two rows high: the shift is under 32, and the slope can take more than 32 bits
    add     r8, r8, #32
    rsb     r7, r8, #32
    mov     r6, lr, lsr r8
    orr     r6, r6, r11, lsl r7
    mov     r11, r11, asr r8        @ r11:r6
    umull   lr, r7, r6, r5
    mla     r11, r5, r11, r7
    b       .Ledge2

.Ledge7:  @ rounded out of the view
    movlt   lr, #0
    movgt   lr, #COLUMNS
    b       .Ledge4

.Lmiss: @ --- not in the cache: transform() ---
    DEPTH
.Ltransform:
    ldmia   r1!, {r3, r7, r8}       @ x
    mul     r3, r10, r3
    mla     r3, lr, r7, r3
    rsb     r3, r8, r3, asr #2
    ldmia   r1!, {r4, r7, r8, r9}   @ y
    mul     r4, r10, r4
    mla     r4, r11, r7, r4
    mla     r4, lr, r8, r4
    rsb     r4, r9, r4, asr #2
    @ outside which planes, into the tag
    ldmia   r1!, {r7, r8, r9, r10}  @ fy, cy, cb, far_z
    mov     r11, r4, asr #8
    mul     lr, r11, r7             @ fy (y >> 8)
    mov     r11, r5, asr #8
    mul     r8, r11, r8             @ cy (z >> 8)
    mul     r9, r11, r9             @ cb (z >> 8)
    cmp     r5, #NEAR_Z
    orrlt   r6, r6, #1
    cmn     r5, r3
    orrmi   r6, r6, #2
    cmp     r5, r3
    orrmi   r6, r6, #4
    cmn     r8, lr
    orrmi   r6, r6, #8
    cmp     r9, lr
    orrlt   r6, r6, #16
    cmp     r5, r10
    orrgt   r6, r6, #32
    ands    r7, r6, #0xFF
    beq     4f
    stmda   r12, {r3, r4, r5, r6}
    mov     r3, r7
    sub     r1, r1, #C_OUT
    ldmdb   r1, {r4, r5, r10, r11}
    b       .Lvertex_done

4:  @ inside them all: on screen too
    ldr     r9, [r1], #4            @ recip_tab - 256 entries
    PROJECT r9
    sub     lr, r12, #12
    stmia   lr, {r3, r4, r5, r6, r7, r8}
    sub     r1, r1, #C_OUT + 4
    ldmdb   r1, {r4, r5, r10, r11}
    stmia   r10, {r7, r8}
    mov     r3, #0
    b       .Lvertex_done

.Lfirst_miss: @ the first, not in the cache: its z, against gone, before the rest
    DEPTH
    ldr     r7, [sp, #S_GONE]
    cmp     r7, r5, asr #20
    bge     .Ltransform
    b       .Lout

@ --- cut to the view: clip_poly() for each plane any vertex is outside of, in order ----------------
.macro DISTANCES_END
    mov     r4, r3, asr #31
    stmia   r1!, {r3, r4}
    subs    r2, r2, #1
    bpl     1b
    bl      .Lcut
2:
.endm
@ a to lr of the way from a to b; r10, r11 scratch
.macro ALONG a, b
    sub     \b, \b, \a
    smull   r10, r11, \b, lr
    mov     \b, r10, lsr #16
    orr     \b, \b, r11, lsl #16
    add     \a, \a, \b
.endm
.Lclip: @ r1 face_consts' vertices, r2 the planes
    sub     r7, r1, #C_VERTS
    str     r7, [sp, #S_CONSTS]
    and     r9, r2, #0xFF
    ldmia   r7, {r10, r11}
    ldmia   sp, {r0, r8}
    ldr     r1, [r7, #C_POLY]
1:  @ the vertices, from the cache
    ldrh    r2, [r0], #2
    bic     r12, r2, #0xF000
    add     r12, r12, r12, lsl #1
    add     r12, r10, r12, lsl #3
    orr     r2, r11, r2, lsl #16
    ldmda   r12, {r3, r4, r5, r6}
    eor     r6, r6, r2
    cmp     r6, #0x100
    bhs     3f
    stmia   r1!, {r3, r4, r5}
    subs    r8, r8, #1
    bne     1b
    b       4f
3:  @ it lost its slot to another of the face's own
    stmdb   sp!, {r0, r1, r7-r11}
    mov     r0, r2, lsr #16
    sub     r1, r12, #12
    ldr     r2, [r7, #C_TRANSFORM]
    mov     lr, pc
    bx      r2
    ldmia   sp!, {r0, r1, r7-r11}
    sub     r0, r0, #2
    b       1b
4:  @ r7 the polygon, r8 its vertices, r9 the planes
    ldr     r8, [sp, #S_N]
    ldr     r7, [r7, #C_POLY]
    tst     r9, #1                  @ near: z - near_z
    beq     2f
    bl      .Lclose
1:
    ldmia   r0!, {r3, r4, r5}
    sub     r3, r5, #NEAR_Z
    DISTANCES_END
    tst     r9, #2                  @ left: z + x
    beq     2f
    bl      .Lclose
1:
    ldmia   r0!, {r3, r4, r5}
    add     r3, r5, r3
    DISTANCES_END
    tst     r9, #4                  @ right: z - x
    beq     2f
    bl      .Lclose
1:
    ldmia   r0!, {r3, r4, r5}
    sub     r3, r5, r3
    DISTANCES_END
    tst     r9, #8                  @ top: cy z + fy y
    beq     2f
    bl      .Lclose
    add     r10, r12, #C_FY
    ldmia   r10, {r10, r11}
    bl      .Lslanted
2:
    tst     r9, #16                 @ bottom: cb z - fy y
    beq     2f
    bl      .Lclose
    ldr     r10, [r12, #C_FY]
    rsb     r10, r10, #0
    ldr     r11, [r12, #C_CB]
    bl      .Lslanted
2:
    tst     r9, #32                 @ far: far_z - z
    beq     2f
    bl      .Lclose
    ldr     r6, [r12, #C_FAR]
1:
    ldmia   r0!, {r3, r4, r5}
    sub     r3, r6, r5
    DISTANCES_END

    @ what is left, on screen
    ldr     r12, [sp, #S_CONSTS]
    str     r8, [sp, #S_N]
    mov     r0, #0
    str     r0, [sp, #S_FV]
    ldr     r1, [r12, #C_PV]
    str     r7, [r1]
    mov     r0, r7
    add     r1, r12, #C_FY_CY16
    ldr     r2, [r12, #C_SV]
    ldr     r6, [r12, #C_RECIP]
    mov     r12, r8
1:
    ldmia   r0!, {r3, r4, r5}
    PROJECT r6
    stmia   r2!, {r7, r8}
    subs    r12, r12, #1
    bne     1b
    ldr     r12, [sp, #S_CONSTS]
    b       .Lshape

.Lclose: @ the first vertex again after the last; r0, r1, r2 for the distances; r12 face_consts
    ldmia   r7, {r3, r4, r5}
    add     r2, r8, r8, lsl #1
    add     r2, r7, r2, lsl #2
    stmia   r2, {r3, r4, r5}
    mov     r0, r7
    add     r1, sp, #S_DIST
    mov     r2, r8
    ldr     r12, [sp, #S_CONSTS]
    bx      lr

.Lslanted: @ r11 z + r10 y, then on to the cut
    ldmia   r0!, {r3, r4, r5}
    smull   r3, r6, r5, r11
    smlal   r3, r6, r4, r10
    stmia   r1!, {r3, r6}
    subs    r2, r2, #1
    bpl     .Lslanted
.Lcut: @ the polygon r7 (r8, S_DIST) into the other of the two, which it leaves in r7, r8
    ldr     r12, [sp, #S_CONSTS]
    ldr     r1, [r12, #C_POLY]
    add     r1, r1, r1
    add     r1, r1, #POLY
    sub     r1, r1, r7
    add     r3, sp, #S_CUT
    stmia   r3, {r1, r9, lr}
    mov     r0, r7
    sub     r2, r8, #1
    mov     r2, r2, lsl #24
    add     r3, sp, #S_DIST + 4
    ldr     r4, [r3]
1:  @ r0 a vertex, r1 out, r2 those after it << 24 and how many are out, r3 its distance's high word, r4
    ldr     r5, [r3, #8]!
    cmp     r4, #0
    ldmplia r0, {r6, r7, r8}
    stmplia r1!, {r6, r7, r8}
    addpl   r2, r2, #1
    add     r0, r0, #12
    eors    r4, r4, r5
    mov     r4, r5
    bmi     3f
2:
    subs    r2, r2, #1 << 24
    bhs     1b
    add     r3, sp, #S_CUT
    ldmia   r3, {r7, r9, lr}
    and     r8, r2, #0xFF
    cmp     r8, #3
    blo     .Lout
    bx      lr
3:  @ the plane is between it and the next: num / den of the way along
    and     r4, r2, #0xFF
    cmp     r4, #MAX_POLY
    bhs     6f
    ldmda   r3, {r4, r5, r6, r7}
    subs    r6, r4, r6
    sbcs    r7, r5, r7
    bpl     4f
    rsbs    r6, r6, #0
    rsc     r7, r7, #0
    rsbs    r4, r4, #0
    rsc     r5, r5, #0
4:
    cmp     r7, #0                  @ both down until den is under 2^30
    cmpeq   r6, #1 << 30
    blo     5f
    movs    r7, r7, lsr #1
    mov     r6, r6, rrx
    movs    r5, r5, lsr #1
    mov     r4, r4, rrx
    b       4b
5:  @ and both up, by recip()'s shift, so that what is left of its sh is always the same
    cmp     r6, #0x8000
    movlo   r6, r6, lsl #16
    movlo   r4, r4, lsl #16
    cmp     r6, #0x800000
    movlo   r6, r6, lsl #8
    movlo   r4, r4, lsl #8
    cmp     r6, #0x8000000
    movlo   r6, r6, lsl #4
    movlo   r4, r4, lsl #4
    cmp     r6, #0x20000000
    movlo   r6, r6, lsl #2
    movlo   r4, r4, lsl #2
    cmp     r6, #0x40000000
    movlo   r6, r6, lsl #1
    movlo   r4, r4, lsl #1
    ldr     r5, [sp, #S_CONSTS]
    ldr     r5, [r5, #C_RECIP]
    mov     r7, r6, lsr #22
    add     r5, r5, r7, lsl #2
    ldmia   r5, {r5, r7}
    mov     r6, r6, lsr #8
    mov     r6, r6, lsl #18
    sub     r7, r5, r7
    umull   r8, r9, r6, r7
    sub     r5, r5, r9
    smull   r8, r9, r5, r4
    mov     lr, r9, asr #13         @ Q16
    sub     r4, r0, #12
    ldmia   r4, {r4-r9}
    ALONG   r4, r7
    ALONG   r5, r8
    ALONG   r6, r9
    stmia   r1!, {r4, r5, r6}
    add     r2, r2, #1
6:
    ldr     r4, [r3]
    b       2b
    .ltorg
    .size face_arm, . - face_arm

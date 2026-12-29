@ The vertices of a face, in ARM: face_verts in render.cpp, bit for bit. render.cpp keeps the C for
@ every other machine.
@
@ int face_verts_arm(const uint16_t * fv, int n, screen_pos * sv, const face_consts_t *, int gone): each of the face's n
@ vertices in view space and on screen, in the cache (view_vert), transformed if this frame hasn't
@ yet. sv gets the screen positions of those inside every clip plane. Returns which planes any of
@ them is outside of, or -1 if the face isn't to be drawn: the first one is farther than gone, or
@ all of them are outside one plane.
@
@ face_consts, as render.cpp lays it out (static_asserts there keep these in step): read in order,
@ up from the vertices.
    .equ C_CACHE, 0         @ the cache's first tag; this frame << 8
    .equ C_VERTS, 8         @ the map's vertices; three rows of the basis (Q14), each with the
                            @ camera's own position along it; fy, cy, cb, far_z;
                            @ recip_tab - 256 entries; fy, cy << 16
    .equ C_OUT, 76 - 8      @ how far past C_VERTS the planes' numbers end
@ view_vert is x, y, z, then its tag (outside which planes, the frame, the vertex), sx, sy. A slot
@ here is the address of its tag.
    .equ NEAR_Z, 4 << 16
    .equ FIRST, 1 << 16     @ in r2: the first vertex hasn't been held against gone yet

    .section .iwram.face_verts_arm, "ax", %progbits
    .arm
    .align 2
    .global face_verts_arm
    .type face_verts_arm, %function
@ r0 fv, r1 face_consts' vertices, r9 sv, r10 the cache's first tag, r11 the frame << 8, and
@ r2: the vertices left after this one << 24, FIRST, inside which planes any is << 8, outside which any is
face_verts_arm:
    push    {r4-r11, lr}
    sub     sp, sp, #12             @ r9 to r11, while a vertex is transformed
    mov     r9, r2
    sub     r2, r1, #1
    mov     r2, r2, lsl #24
    orr     r2, r2, #FIRST
    mov     r1, r3
    ldmia   r1!, {r10, r11}
1:
    ldrh    r7, [r0], #2
    mov     r8, r7, lsl #20         @ its slot: 24 bytes for each vertex modulo 4096
    mov     r8, r8, lsr #20
    add     r8, r8, r8, lsl #1
    add     r12, r10, r8, lsl #3
    orr     r6, r11, r7, lsl #16    @ its tag, but for the planes
    ldr     r3, [r12]
    eor     r4, r3, r6
    movs    r4, r4, lsr #8
    bne     3f
    ands    r3, r3, #0xFF
    ldmeqib r12, {r7, r8}
    stmeqia r9, {r7, r8}
2:  @ r3: outside which planes this one is
    add     r9, r9, #8
    eor     r4, r3, #0xFF
    orr     r2, r2, r3
    orr     r2, r2, r4, lsl #8
    tst     r2, #FIRST
    bne     5f
    subs    r2, r2, #1 << 24
    bcs     1b
    and     r0, r2, #0xFF
    and     r2, r2, #0xFF00
    cmp     r2, #0xFF00             @ less: they are all outside one plane
    mvnne   r0, #0
    add     sp, sp, #12
    pop     {r4-r11, lr}
    bx      lr

5:  @ the first, against gone, both in 16 map units
    bic     r2, r2, #FIRST
    ldr     r4, [r12, #-4]
    ldr     r5, [sp, #48]           @ the fifth argument
    cmp     r5, r4, asr #20
    blt     6f
    subs    r2, r2, #1 << 24
    bcs     1b
6:
    mvn     r0, #0
    add     sp, sp, #12
    pop     {r4-r11, lr}
    bx      lr

3:  @ --- not in the cache: transform() ---
    stmia   sp, {r9, r10, r11}
    add     r7, r7, r7, lsl #1
    ldr     r8, [r1], #4
    add     r7, r8, r7, lsl #2
    ldmia   r7, {r10, r11, lr}
    mov     r10, r10, asr #12       @ Q4
    mov     r11, r11, asr #12
    mov     lr, lr, asr #12
    ldmia   r1!, {r3, r7, r8, r9}   @ right
    mul     r3, r10, r3
    mla     r3, r11, r7, r3
    mla     r3, lr, r8, r3
    rsb     r3, r9, r3, asr #2      @ x
    ldmia   r1!, {r4, r7, r8, r9}   @ down
    mul     r4, r10, r4
    mla     r4, r11, r7, r4
    mla     r4, lr, r8, r4
    rsb     r4, r9, r4, asr #2      @ y
    ldmia   r1!, {r5, r7, r8, r9}   @ forward
    mul     r5, r10, r5
    mla     r5, r11, r7, r5
    mla     r5, lr, r8, r5
    rsb     r5, r9, r5, asr #2      @ z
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
    ldmia   sp, {r9, r10, r11}
    sub     r1, r1, #C_OUT
    b       2b

4:  @ inside them all: project(). 1/z as recip() has it, but z is 2^18 or more, so that the shifts
    @ below 2^15 never are, and x / z is in the high word of its product.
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
    ldmia   r1, {r9, r10, r11}      @ recip_tab - 256 entries, fy, cy << 16
    stmdb   sp!, {r10, r11}
    mov     r10, r7, lsr #22
    add     r9, r9, r10, lsl #2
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
    ldmia   sp!, {r9, r10}
    mla     r8, r11, r9, r10        @ sy
    sub     lr, r12, #12
    stmia   lr, {r3, r4, r5, r6, r7, r8}
    ldmia   sp, {r9, r10, r11}
    stmia   r9, {r7, r8}
    mov     r3, #0
    sub     r1, r1, #C_OUT
    b       2b
    .size face_verts_arm, . - face_verts_arm

@ void face_edges_arm(const screen_pos * sv, int n, uint8_t (*edges)[160], const face_consts_t *): the
@ face's n edges, sv[0] once more after its last vertex: for each row, the first pixel column at or
@ right of the edge, 0 to 120, in edges[0] for an edge that goes down and edges[1] for one that goes
@ up. As edge() in render.cpp.
    .equ C_RECIP, 76
    .equ C_VH, 88
    .equ MAX_ROWS, 160
    .equ COLUMNS, 120

    .section .iwram.face_edges_arm, "ax", %progbits
    .arm
    .align 2
    .global face_edges_arm
    .type face_edges_arm, %function
@ r0 sv, r1 edges left, r2 edges, r3 consts; r4, r5 the edge's top, r6, r7 its bottom
face_edges_arm:
    push    {r4-r11, lr}
1:
    ldmia   r0, {r4, r5, r6, r7}
    add     r0, r0, #8
    mov     r12, r2
    cmp     r5, r7
    beq     8f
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
    ble     8f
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
    mov     r7, r7, lsr #8          @ the fraction, at the top, as in face_verts_arm
    mov     r7, r7, lsl #18
    sub     r11, r10, r11
    umull   lr, r11, r7, r11
    sub     r10, r10, r11
    smull   lr, r11, r10, r6        @ the slope, columns a row (Q16): this >> (sh - 16)
    cmp     r8, #0
    blt     5f
    mov     r6, r11, asr r8
    smull   lr, r11, r6, r5
2:
    mov     lr, lr, lsr #16
    orr     lr, lr, r11, lsl #16
    add     r4, r4, lr              @ the column at the first row's middle
    add     r4, r4, #0x8000
    sub     r4, r4, #1
3:
    mov     lr, r4, asr #16
    cmp     lr, #COLUMNS
    bhi     7f
4:
    strb    lr, [r12], #1
    add     r4, r4, r6
    subs    r9, r9, #1
    bne     3b
8:
    subs    r1, r1, #1
    bne     1b
    pop     {r4-r11, lr}
    bx      lr

5:  @ under two rows high: the shift is under 32, and the slope can take more than 32 bits
    add     r8, r8, #32
    rsb     r7, r8, #32
    mov     r6, lr, lsr r8
    orr     r6, r6, r11, lsl r7
    mov     r11, r11, asr r8        @ r11:r6
    umull   lr, r7, r6, r5
    mla     r11, r5, r11, r7
    b       2b

7:  @ rounded out of the view
    movlt   lr, #0
    movgt   lr, #COLUMNS
    b       4b
    .size face_edges_arm, . - face_edges_arm

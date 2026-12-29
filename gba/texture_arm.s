@ How a face's texture lies on screen, in ARM: setup_affine and setup_face in render.cpp, bit for bit. render.cpp
@ keeps the C for every other machine, and the texture, colormap and fog for all.
@
@ int setup_affine_arm(active_face *): u and v fitted through three of the face's vertices, as au, bu, cu, av, bv,
@   cv and duv; or 0, if they are all but in a line on screen.
@ int setup_face_arm(active_face *): in perspective, as qa, qb, qc, ua to vc and the shifts. Returns how far the
@   camera is in front of the face's plane (Q16, 1 or more).
@
@ active_face, as render.cpp lays it out (static_asserts there keep all of these in step):
    .equ F_AU, 8            @ au, bu, cu; av, bv, cv; duv
    .equ F_QA, 36           @ qa, qb, qc; ua, ub, uc; va, vb, vc; ushift, vshift
    .equ F_UA, 48
    .equ F_VA, 60
    .equ F_USHIFT, 72
    .equ F_VSHIFT, 76
    .equ F_BX0, 100         @ bx0, by0, bx1, by1, n
    .equ F_N, 116
@ face_consts (see face_arm.s). The basis is at C_FORWARD: forward, right, down, each with one word more
    .equ C_TAG, 0
    .equ C_FORWARD, 20
    .equ C_RECIP, 80
    .equ C_SV, 108
    .equ C_PV, 124
    .equ C_CAM, 172
    .equ C_KY, 184          @ ky, ray_y0()
    .equ C_PLANES, 192
    .equ C_WHOLE, 196       @ where whole is
@ map::face: plane (16 bits), side (8); s, soff, t, toff from 12. map::plane: n, dist.
    .equ FACE_S, 12
@ ray_kx() is 4, ray_x0() 238: 120 columns
    .equ RAY_X0, 238
@ The stack frame:
    .equ S_BACK, 0          @ the way back from axes
    .equ S_F, 4
    .equ S_S, 8             @ s in view space (Q24: right, down, forward), u at the camera; and t's
    .equ S_T, 24
    .equ S_U, 40            @ affine: u at each of the three vertices, less that at the camera; and v
    .equ S_V, 52
    .equ S_X0, 64           @ the first's x, y, less half a pixel
    .equ S_A, 72
    .equ S_I1, 76           @ the second's place among the vertices, and the third's
    .equ S_NP, 40           @ perspective: np << 3, dp
    .equ S_DP, 52
    .equ S_BOX, 56          @ bx0, by0, and how far to bx1, by1
    .equ S_KY, 72           @ ky, ray_y0()
    .equ S_SIZE, 84

    .section .iwram.texture_arm, "ax", %progbits
    .arm
    .align 2

@ out = (a . row r8, r9, r10) >> 14; r12, lr scratch. With no \b, the row's middle is 0.
.macro VIEW a, b, c, at
    smull   r12, lr, \a, r8
    .ifnb   \b
    smlal   r12, lr, \b, r9
    .endif
    smlal   r12, lr, \c, r10
    mov     r12, r12, lsr #14
    orr     r12, r12, lr, lsl #18
    str     r12, [sp, #\at]
.endm
@ out = (a . cam) >> 24 + off, wrapped to 64 texels
.macro AT_CAMERA a, b, c, off, at
    smull   r12, lr, r8, \a
    smlal   r12, lr, r9, \b
    smlal   r12, lr, r10, \c
    add     \off, \off, r12, lsr #24
    add     \off, \off, lr, lsl #8
    mov     \off, \off, lsl #10
    mov     \off, \off, lsr #10
    str     \off, [sp, #\at]
.endm

@ The texture's axes in view space, into S_S and S_T. r0 the map::face, r11 face_consts, which it keeps
axes:
    str     lr, [sp, #S_BACK]
    add     r0, r0, #FACE_S
    ldmia   r0, {r0-r7}
    add     r11, r11, #C_FORWARD
    ldmia   r11!, {r8, r9, r10, r12}
    VIEW    r0, r1, r2, S_S + 8
    VIEW    r4, r5, r6, S_T + 8
    ldmia   r11!, {r8, r10, r12}
    VIEW    r0, , r2, S_S
    VIEW    r4, , r6, S_T
    ldmia   r11, {r8, r9, r10}
    VIEW    r0, r1, r2, S_S + 4
    VIEW    r4, r5, r6, S_T + 4
    sub     r11, r11, #C_FORWARD + 28
    add     r12, r11, #C_CAM
    ldmia   r12, {r8, r9, r10}
    AT_CAMERA r0, r1, r2, r3, S_S + 12
    AT_CAMERA r4, r5, r6, r7, S_T + 12
    ldr     lr, [sp, #S_BACK]
    bx      lr

    .global setup_affine_arm
    .type setup_affine_arm, %function
setup_affine_arm:
    push    {r4-r11, lr}
    sub     sp, sp, #S_SIZE
    ldr     r11, =face_at
    ldr     r11, [r11]
    str     r0, [sp, #S_F]
    ldr     r0, [r0]
    bl      axes

@ --- the first vertex, and those a third and two thirds of the way round: where their x, y, z end ---
    ldr     r0, [sp, #S_F]
    ldr     r0, [r0, #F_N]
    mov     r1, #86
    mul     r2, r0, r1
    mov     r3, r2, lsr #7          @ 2 n / 3
    mov     r2, r2, lsr #8          @ n / 3: right up to 127
    add     r1, sp, #S_I1
    stmia   r1, {r2, r3}
    ldr     r1, [r11, #C_WHOLE]
    ldr     r1, [r1]
    cmp     r1, #0
    beq     1f
    ldr     r4, [r11, #C_TAG]       @ in the cache
    mov     r2, r2, lsl #1
    mov     r3, r3, lsl #1
    ldrh    r0, [r1]
    ldrh    r2, [r1, r2]
    ldrh    r3, [r1, r3]
    bic     r0, r0, #0xF000
    bic     r2, r2, #0xF000
    bic     r3, r3, #0xF000
    add     r0, r0, r0, lsl #1
    add     r2, r2, r2, lsl #1
    add     r3, r3, r3, lsl #1
    add     r0, r4, r0, lsl #3
    add     r12, r4, r2, lsl #3
    add     lr, r4, r3, lsl #3
    b       2f
1:  @ or cut to the view
    ldr     r0, [r11, #C_PV]
    ldr     r0, [r0]
    add     r0, r0, #12
    add     r2, r2, r2, lsl #1
    add     r3, r3, r3, lsl #1
    add     r12, r0, r2, lsl #2
    add     lr, r0, r3, lsl #2
2:

@ --- u and v at each, less those at the camera -----------------------------------------------------
@ r1 to r3 s, r4 to r6 t; r7 to r11 scratch
.macro ALONG_AXIS a, b, c, at
    smull   r10, r11, r7, \a
    smlal   r10, r11, r8, \b
    smlal   r10, r11, r9, \c
    mov     r10, r10, lsr #24
    orr     r10, r10, r11, lsl #8
    str     r10, [sp, #\at]
.endm
.macro VERTEX from, k
    ldmdb   \from, {r7, r8, r9}
    ALONG_AXIS r1, r2, r3, S_U + 4 * \k
    ALONG_AXIS r4, r5, r6, S_V + 4 * \k
.endm
    add     r4, sp, #S_S
    ldmia   r4, {r1, r2, r3}
    add     r4, sp, #S_T
    ldmia   r4, {r4, r5, r6}
    VERTEX  r0, 0
    VERTEX  r12, 1
    VERTEX  lr, 2

@ --- fit_plane(): what u's fit and v's share -------------------------------------------------------
    ldr     r11, =face_at
    ldr     r11, [r11]
    ldr     r8, [r11, #C_SV]
    add     r9, sp, #S_I1
    ldmia   r9, {r9, r10}
    ldmia   r8, {r4, r5}
    add     r9, r8, r9, lsl #3
    ldmia   r9, {r0, r1}
    add     r10, r8, r10, lsl #3
    ldmia   r10, {r2, r3}
    sub     r0, r0, r4              @ r0 dx1, r1 dy1, r2 dx2, r3 dy2, Q4
    mov     r0, r0, asr #12
    sub     r1, r1, r5
    mov     r1, r1, asr #12
    sub     r2, r2, r4
    mov     r2, r2, asr #12
    sub     r3, r3, r5
    mov     r3, r3, asr #12
    sub     r4, r4, #0x8000
    sub     r5, r5, #0x8000
    add     r6, sp, #S_X0
    stmia   r6, {r4, r5}
    rsb     r1, r1, #0              @ -dy1, -dx2 from here on
    rsb     r2, r2, #0
    mul     r7, r3, r0
    mul     r8, r2, r1
    sub     r7, r7, r8              @ det, Q8: dx1 dy2 - dx2 dy1
    mov     r6, r7, asr #31         @ r6 its sign
    eor     r7, r7, r6
    sub     r7, r7, r6
    cmp     r7, #64                 @ under 1/4 of a pixel squared
    blo     .Lin_line
    mov     r5, #25                 @ recip(): 1 / det is r4 / 2^(r5 + 36)
    cmp     r7, #0x8000
    movlo   r7, r7, lsl #16
    sublo   r5, r5, #16
    cmp     r7, #0x800000
    movlo   r7, r7, lsl #8
    sublo   r5, r5, #8
    cmp     r7, #0x8000000
    movlo   r7, r7, lsl #4
    sublo   r5, r5, #4
    cmp     r7, #0x20000000
    movlo   r7, r7, lsl #2
    sublo   r5, r5, #2
    cmp     r7, #0x40000000
    movlo   r7, r7, lsl #1
    sublo   r5, r5, #1
    ldr     r8, [r11, #C_RECIP]
    mov     r9, r7, lsr #22
    add     r8, r8, r9, lsl #2
    ldmia   r8, {r4, r8}
    mov     r7, r7, lsr #8          @ the fraction, 14 bits, at the top
    mov     r7, r7, lsl #18
    sub     r8, r4, r8
    umull   r9, r10, r7, r8
    sub     r4, r4, r10

@ --- the slopes ------------------------------------------------------------------------------------
@ out = r10:r9 / det: solve(). The number is cut to 32 bits, m down, first. r11, r12 scratch
.macro SOLVE out
    mov     r11, r10, lsl #1
    orr     r11, r11, r9, lsr #31
    eors    r11, r11, r10, asr #31  @ what is over 31 bits of it, but for its sign
    mov     r12, #0
    beq     2f
1:
    add     r12, r12, #1
    movs    r11, r11, lsr #1
    bne     1b
    mov     r9, r9, lsr r12
    rsb     r11, r12, #32
    orr     r9, r9, r10, lsl r11
2:
    smull   r11, r10, r4, r9
    subs    r12, r5, r12            @ down by this and 32
    movpl   \out, r10, asr r12
    rsbmi   r9, r12, #0             @ or by under 32, for a sliver
    addmi   r12, r12, #32
    movmi   \out, r11, lsr r12
    orrmi   \out, \out, r10, lsl r9
    eor     \out, \out, r6
    sub     \out, \out, r6
.endm
@ From \val, its values at the vertices: a in r7, b in r8, c in r9, into the face from \to; \u0 its value at the camera
.macro FIT val, u0, to
    add     r9, sp, #\val
    ldmia   r9, {r9, r10, r11}
    sub     r7, r10, r9             @ du1
    sub     r8, r11, r9             @ du2
    smull   r9, r10, r7, r3
    smlal   r9, r10, r8, r1
    SOLVE   lr
    smull   r9, r10, r8, r0
    smlal   r9, r10, r7, r2
    SOLVE   r8
    mov     r7, lr
    add     r11, sp, #S_X0
    ldmia   r11, {r11, r12}
    smull   r9, r10, r11, r7
    smlal   r9, r10, r12, r8
    mov     r9, r9, lsr #16
    orr     r9, r9, r10, lsl #16
    ldr     r10, [sp, #\val]
    ldr     r11, [sp, #\u0]
    sub     r9, r10, r9
    add     r9, r9, r11
    ldr     r10, [sp, #S_F]
    add     r11, r10, #\to
    stmia   r11!, {r7, r8, r9}
.endm
    FIT     S_U, S_S + 12, F_AU
    str     r7, [sp, #S_A]
    FIT     S_V, S_T + 12, F_AU + 12
    ldr     r8, [sp, #S_A]
    mov     r8, r8, asr #6          @ pack_step(au, av)
    mov     r8, r8, lsl #16
    add     r8, r8, r7, asr #6
    str     r8, [r11]
    mov     r0, #1
    add     sp, sp, #S_SIZE
    pop     {r4-r11, lr}
    bx      lr
.Lin_line:
    mov     r0, #0
    add     sp, sp, #S_SIZE
    pop     {r4-r11, lr}
    bx      lr
    .size setup_affine_arm, . - setup_affine_arm

    .global setup_face_arm
    .type setup_face_arm, %function
setup_face_arm:
    push    {r4-r11, lr}
    sub     sp, sp, #S_SIZE
    ldr     r11, =face_at
    ldr     r11, [r11]
    str     r0, [sp, #S_F]
    add     r1, r0, #F_BX0
    ldmia   r1, {r1, r2, r3, r4}
    sub     r3, r3, r1
    sub     r4, r4, r2
    add     r5, r11, #C_KY
    ldmia   r5, {r5, r6, r7}        @ ky, ray_y0(), planes
    add     r8, sp, #S_BOX
    stmia   r8, {r1-r6}

@ --- face_plane() ----------------------------------------------------------------------------------
    ldr     r0, [r0]
    ldr     r1, [r0]
    mov     r2, r1, lsl #16
    add     r7, r7, r2, lsr #12
    ldmia   r7, {r4, r5, r6, r7}    @ the way the face points
    tst     r1, #0xFF0000
    rsbne   r4, r4, #0
    rsbne   r5, r5, #0
    rsbne   r6, r6, #0
    rsbne   r7, r7, #0
    add     r12, r11, #C_CAM
    ldmia   r12, {r8, r9, r10}
    smull   r12, lr, r8, r4
    smlal   r12, lr, r9, r5
    smlal   r12, lr, r10, r6
    mov     r12, r12, lsr #30
    orr     r12, r12, lr, lsl #2
    sub     r12, r12, r7
    cmp     r12, #1
    movlt   r12, #1
    str     r12, [sp, #S_DP]
.macro NORMAL out, b
    smull   r12, lr, r4, r8
    .ifnb   \b
    smlal   r12, lr, r5, \b
    .endif
    smlal   r12, lr, r6, r10
    mov     r12, r12, lsr #23
    orr     r12, r12, lr, lsl #9
    rsb     \out, r12, #0
.endm
    add     r7, r11, #C_FORWARD
    ldmia   r7!, {r8, r9, r10, r12}
    NORMAL  r3, r9
    ldmia   r7!, {r8, r10, r12}
    NORMAL  r1
    ldmia   r7, {r8, r9, r10}
    NORMAL  r2, r9
    add     r12, sp, #S_KY
    ldmia   r12, {r7, r8}
    mov     r4, r1, lsl #2          @ qa
    mul     r5, r2, r7              @ qb
    mul     r6, r2, r8              @ qc
    rsb     r9, r3, r3, lsl #4
    add     r6, r6, r9, lsl #4
    mov     r9, #RAY_X0
    mul     r10, r1, r9
    sub     r6, r6, r10
    ldr     r12, [sp, #S_F]
    add     r12, r12, #F_QA
    stmia   r12, {r4, r5, r6}
    mov     r1, r1, lsl #3
    mov     r2, r2, lsl #3
    mov     r3, r3, lsl #3
    add     r12, sp, #S_NP
    stmia   r12, {r1, r2, r3}
    bl      axes

@ --- each axis -------------------------------------------------------------------------------------
@ hi:lo += n (hi:lo of \x), n from 0 up
.macro ADD64 lo, hi, xlo, xhi, n
    umlal   \lo, \hi, \xlo, \n
    mla     \hi, \xhi, \n, \hi
.endm
.macro MUL64 lo, hi, xlo, xhi, n
    umull   \lo, \hi, \xlo, \n
    mla     \hi, \xhi, \n, \hi
.endm
@ hi:lo = (dp s + (u0 np << 3)) >> 8
.macro PU lo, hi, s, np
    smull   \lo, \hi, r7, \s
    smlal   \lo, \hi, \np, r3
    mov     \lo, \lo, lsr #8
    orr     \lo, \lo, \hi, lsl #24
    mov     \hi, \hi, asr #8
.endm
@ r6:r7 is the most at a corner, r3:r0 the least: \hi:\lo more on one side than on the other
.macro SPREAD lo, hi
    cmp     \hi, #0
    blt     1f
    adds    r6, r6, \lo
    adc     r7, r7, \hi
    b       2f
1:
    adds    r0, r0, \lo
    adc     r3, r3, \hi
2:
.endm
.macro AXIS s, to, shift
    add     r0, sp, #\s
    ldmia   r0, {r0, r1, r2, r3}
    add     r4, sp, #S_NP
    ldmia   r4, {r4, r5, r6, r7}
    PU      r8, r9, r0, r4
    PU      r10, r11, r1, r5
    PU      r12, lr, r2, r6
    mov     r0, #240                @ r2:r1 = C = 240 k2 + ray_y0() k1 - ray_x0() k0
    MUL64   r1, r2, r12, lr, r0
    ldr     r3, [sp, #S_KY + 4]
    ADD64   r1, r2, r10, r11, r3
    cmp     r3, #0
    sublt   r2, r2, r10
    rsbs    r4, r8, #0
    rsc     r5, r9, #0
    mov     r0, #RAY_X0
    ADD64   r1, r2, r4, r5, r0
    ldr     r3, [sp, #S_KY]
    MUL64   r4, r5, r10, r11, r3    @ r5:r4 = B = ky k1
    mov     r9, r9, lsl #2          @ r9:r8 = A = 4 k0
    orr     r9, r9, r8, lsr #30
    mov     r8, r8, lsl #2
    @ its value at a corner of the face's bounds, and how much it is more at the others
    mov     r6, r1
    mov     r7, r2
    ldr     r0, [sp, #S_BOX]
    ADD64   r6, r7, r8, r9, r0
    cmp     r0, #0
    sublt   r7, r7, r8
    ldr     r0, [sp, #S_BOX + 4]
    ADD64   r6, r7, r4, r5, r0
    ldr     r0, [sp, #S_BOX + 8]
    MUL64   r10, r11, r8, r9, r0
    ldr     r0, [sp, #S_BOX + 12]
    MUL64   r12, lr, r4, r5, r0
    mov     r0, r6
    mov     r3, r7
    SPREAD  r10, r11
    SPREAD  r12, lr
    cmp     r7, #0                  @ the bits the bigger of the two takes, either's sign aside
    bge     1f
    rsbs    r6, r6, #0
    rsc     r7, r7, #0
1:
    cmp     r3, #0
    bge     1f
    rsbs    r0, r0, #0
    rsc     r3, r3, #0
1:
    orr     r6, r6, r0
    orrs    r0, r7, r3
    mov     r3, #32 - 29
    moveq   r0, r6
    mvneq   r3, #28                 @ -29
    cmp     r0, #0x10000
    movhs   r0, r0, lsr #16
    addhs   r3, r3, #16
    cmp     r0, #0x100
    movhs   r0, r0, lsr #8
    addhs   r3, r3, #8
    cmp     r0, #0x10
    movhs   r0, r0, lsr #4
    addhs   r3, r3, #4
    cmp     r0, #4
    movhs   r0, r0, lsr #2
    addhs   r3, r3, #2
    cmp     r0, #2
    movhs   r0, #2
    add     r3, r3, r0
    cmp     r3, #31                 @ all of them down by so much, r3: 29 bits are left
    bhi     3f
    rsb     r0, r3, #32
    mov     r8, r8, lsr r3
    orr     r8, r8, r9, lsl r0
    mov     r9, r4, lsr r3
    orr     r9, r9, r5, lsl r0
    mov     r10, r1, lsr r3
    orr     r10, r10, r2, lsl r0
2:
    ldr     r0, [sp, #S_F]
    add     r3, r3, #5
    str     r3, [r0, #\shift]
    add     r0, r0, #\to
    stmia   r0, {r8, r9, r10}
    .subsection 1
3:  @ or up, or by 32 and more
    cmp     r3, #0
    rsblt   r0, r3, #0
    movlt   r8, r8, lsl r0
    movlt   r9, r4, lsl r0
    movlt   r10, r1, lsl r0
    subge   r0, r3, #32
    movge   r8, r9, asr r0
    movge   r9, r5, asr r0
    movge   r10, r2, asr r0
    b       2b
    .previous
.endm
    AXIS    S_S, F_UA, F_USHIFT
    AXIS    S_T, F_VA, F_VSHIFT
    ldr     r0, [sp, #S_DP]
    add     sp, sp, #S_SIZE
    pop     {r4-r11, lr}
    bx      lr
    .size setup_face_arm, . - setup_face_arm
    .ltorg

@ What the renderer's .s files share: where render.cpp's structures have what they read (it asserts every number here
@ and in them), and recip().

@ active_face
    .equ F_MODE, 5
    .equ F_AU, 8            @ au, bu, cu; av, bv, cv; duv
    .equ F_AV, 20
    .equ F_DUV, 32
    .equ F_QA, 36           @ qa, qb, qc; ua, ub, uc; va, vb, vc; ushift, vshift
    .equ F_UA, 48
    .equ F_VA, 60
    .equ F_USHIFT, 72
    .equ F_VSHIFT, 76
    .equ F_TEX, 80
    .equ F_CMAP, 84

@ face_consts: the cache's first tag; this frame << 8; two words for face_arm; then, read in order, up from
@ C_VERTS: the map's vertices; three rows of the basis (Q14), each with the camera's own position along it,
@ forward, right (whose second is always 0, and left out) and down; fy, cy, cb, far_z; recip_tab less 256
@ entries; fy, cy << 16
    .equ C_TAG, 0
    .equ C_VERTS, 16
    .equ C_FORWARD, 20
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
    .equ C_CAM, 172
    .equ C_KY, 184          @ ky, ray_y0(), planes
    .equ C_WHOLE, 196       @ where whole is

@ scanline: n, 12 starts, 12 ends; bytes
    .equ LINE, 25
    .equ GAPS, 12
    .equ FULL, 0xFF

@ recip()'s shift: x, 1 to 2^31, up by k into [2^30, 2^31); n is \from \op k. For an x of 2^15 or more, \small is 0
.macro NORM x, n, from=0, op=add, small=1
    mov     \n, #\from
    .if     \small
    cmp     \x, #0x8000
    movlo   \x, \x, lsl #16
    \op\()lo \n, \n, #16
    .endif
    cmp     \x, #0x800000
    movlo   \x, \x, lsl #8
    \op\()lo \n, \n, #8
    cmp     \x, #0x8000000
    movlo   \x, \x, lsl #4
    \op\()lo \n, \n, #4
    cmp     \x, #0x20000000
    movlo   \x, \x, lsl #2
    \op\()lo \n, \n, #2
    cmp     \x, #0x40000000
    movlo   \x, \x, lsl #1
    \op\()lo \n, \n, #1
.endm

@ And its r, of an x so shifted, which it loses: from \table, C_RECIP. b, a higher register than r, lo and hi are
@ scratch; r can be \table, and b lo or hi
.macro RECIP x, table, r, b, lo, hi
    mov     \b, \x, lsr #22
    add     \r, \table, \b, lsl #2
    ldmia   \r, {\r, \b}
    mov     \x, \x, lsr #8          @ the fraction, 14 bits, at the top: the product's high word is it >> 14
    mov     \x, \x, lsl #18
    sub     \b, \r, \b
    umull   \lo, \hi, \x, \b
    sub     \r, \r, \hi
.endm

@ The renderer's walk of the map's tree, front to back, in ARM: walk and box_culled in render.cpp,
@ which keeps the C for every other machine. It visits, marks and draws the same, in the same order.
@
@ void walk_arm(walk_consts_t *, int planes): from the root, planes those of the view it can cross.
@
@ Not recursive: on the stack is, for each node whose near side is being walked, which planes its box
@ crosses, and its address with the side the camera is on in bit 0; under them all, a 0.
@
@ walk_consts_t, as render.cpp lays it out (static_asserts there keep these in step):
    .equ K_BOX, 0           @ box_planes: 5 of 24 bytes, n and d first
    .equ K_CAM, 120         @ the camera, Q4
    .equ K_NODES, 132
    .equ K_NODE_FRAME, 136
    .equ K_LEAVES, 140
    .equ K_LEAF_FRAME, 144
    .equ K_PLANES, 148
    .equ K_FACES, 152
    .equ K_FACE_FRAME, 156
    .equ K_MARKS, 160
    .equ K_WATCH, 164
    .equ K_DUE, 168
    .equ K_LINES_LEFT, 172
    .equ K_DRAW_FACE, 176
    .equ K_LEAF_HERE, 180
    .equ K_NODE_HIDDEN, 184
    .equ K_NODE_SIDE, 188
    .equ K_VIS_FRAME, 192
    .equ K_FRAME, 196
    .equ K_CUR, 200         @ the node or leaf the walk is at
    .equ K_SP, 204
@ map::node: plane 0, children 2 and 4, mins 6, maxs 12, firstface 18, numfaces 20; 24 bytes.
@ map::leaf: mins 4, maxs 10, firstmark 16, nummarks 18; 24 bytes. map::face: side 2; 44 bytes.
    .equ SLACK, 1 << 15     @ box_slack
    .equ FEW_MARKS, 3
    .equ CLOSE, 8 << 16     @ side_of: nearer a plane than this, exactly

    .section .iwram.walk_arm, "ax", %progbits
    .arm
    .align 2
    .global walk_arm
    .type walk_arm, %function

.macro CALL at
    ldr     r3, [r9, #\at]
    mov     lr, pc
    bx      r3
.endm

@ The box in r0 to r2 (mins) and r3 to r5 (maxs) against plane k: to .Lup, out of view, if its corner
@ farthest in is outside; if its corner farthest out is inside, out of r11 with the plane.
.macro PLANE k
    tst     r11, #1 << \k
    beq     1f
    .if \k
    add     r6, r12, #K_BOX + 24 * \k
    ldmia   r6, {r6, r7, r8, r9}
    .else
    ldmia   r12, {r6, r7, r8, r9}
    .endif
    cmp     r6, #0
    mlagt   r10, r6, r3, r9
    mlale   r10, r6, r0, r9
    mlagt   r9, r6, r0, r9
    mlale   r9, r6, r3, r9
    cmp     r7, #0
    mlagt   r10, r7, r4, r10
    mlale   r10, r7, r1, r10
    mlagt   r9, r7, r1, r9
    mlale   r9, r7, r4, r9
    cmp     r8, #0
    mlagt   r10, r8, r5, r10
    mlale   r10, r8, r2, r10
    mlagt   r9, r8, r2, r9
    mlale   r9, r8, r5, r9
    cmn     r10, #SLACK
    blt     .Lup
    cmp     r9, #SLACK
    bicge   r11, r11, #1 << \k
1:
.endm

@ r12 walk_consts, but where C is called, r9; r11 the planes the box can cross; lr the node's address
walk_arm:
    push    {r4-r11, lr}
    sub     sp, sp, #4
    mov     r12, r0
    str     sp, [r12, #K_SP]
    mov     r11, r1
    mov     lr, #0
    stmdb   sp!, {r11, lr}
    mov     r0, #0
.Lvisit: @ r0: a node, or below 0 a leaf
    cmp     r0, #0
    blt     .Lleaf
    ldr     r1, [r12, #K_NODE_FRAME]
    ldr     r2, [r12, #K_VIS_FRAME]
    ldrb    r1, [r1, r0]
    cmp     r1, r2
    bne     .Lup
    str     r0, [r12, #K_CUR]
    ldr     r1, [r12, #K_NODES]
    add     r0, r0, r0, lsl #1
    add     lr, r1, r0, lsl #3
    cmp     r11, #0
    beq     .Lin_view
    ldmib   lr, {r0, r2, r4, r5}    @ all of the box at once, two numbers a word
    mov     r0, r0, asr #16
    mov     r1, r2, lsl #16
    mov     r1, r1, asr #16
    mov     r2, r2, asr #16
    mov     r3, r4, lsl #16
    mov     r3, r3, asr #16
    mov     r4, r4, asr #16
    mov     r5, r5, lsl #16
    mov     r5, r5, asr #16
.Lbox:
    PLANE 0
    PLANE 1
    PLANE 2
    PLANE 3
    PLANE 4
    tst     lr, #1
    bne     .Lleaf_box_in_view
.Lin_view:
    ldr     r0, [r12, #K_CUR]
    ldr     r1, [r12, #K_DUE]
    ldrb    r1, [r1, r0, lsr #3]
    and     r2, r0, #7
    mov     r1, r1, lsr r2
    tst     r1, #1
    bne     .Lhidden
.Lside: @ side_of
    ldrh    r0, [lr]
    ldr     r1, [r12, #K_PLANES]
    add     r0, r1, r0, lsl #4
    ldmia   r0, {r0, r1, r2, r3}
    add     r4, r12, #K_CAM
    ldmia   r4, {r4, r5, r6}
    mov     r0, r0, asr #18
    mov     r1, r1, asr #18
    mov     r2, r2, asr #18
    mul     r7, r4, r0
    mla     r7, r5, r1, r7
    mla     r7, r6, r2, r7
    sub     r7, r7, r3
    cmp     r7, #CLOSE
    ble     2f
.Lfront:
    ldrsh   r0, [lr, #2]
    stmdb   sp!, {r11, lr}
    b       .Lvisit
2:
    cmn     r7, #CLOSE
    bge     3f
.Lbehind:
    ldrsh   r0, [lr, #4]
    orr     lr, lr, #1
    stmdb   sp!, {r11, lr}
    b       .Lvisit
3:
    mov     r9, r12
    mov     r10, lr
    ldr     r0, [r9, #K_CUR]
    CALL    K_NODE_SIDE
    mov     r12, r9
    mov     lr, r10
    cmp     r0, #0
    beq     .Lfront
    b       .Lbehind

.Lhidden: @ the node is due a test for being behind what is drawn
    mov     r9, r12
    mov     r10, lr
    CALL    K_NODE_HIDDEN
    mov     r12, r9
    mov     lr, r10
    cmp     r0, #0
    beq     .Lside

.Lup: @ all of that is walked: the last node's own faces, then its far side
    ldmia   sp!, {r11, lr}
    mov     r9, r12
    movs    r10, lr
    beq     .Ldone
    bic     r3, r10, #1
    ldrh    r4, [r3, #18]
    ldrh    r5, [r3, #20]
    ldr     r6, [r9, #K_FACE_FRAME]
    ldr     r7, [r9, #K_FRAME]
    ldr     r8, [r9, #K_FACES]
    adds    r5, r5, r4
    b       5f
4:
    ldrb    r0, [r6, r4]
    cmp     r0, r7
    beq     6f
    add     r4, r4, #1
5:
    cmp     r4, r5
    blo     4b
    bic     r3, r10, #1
    tst     r10, #1
    ldreqsh r0, [r3, #4]
    ldrnesh r0, [r3, #2]
    mov     r12, r9
    b       .Lvisit
6:  @ in a leaf that was walked: draw it if it faces the camera
    add     r1, r4, r4, lsl #2
    add     r1, r4, r1, lsl #1
    add     r1, r8, r1, lsl #2
    ldrb    r1, [r1, #2]
    and     r2, r10, #1
    cmp     r1, r2
    addne   r4, r4, #1
    bne     5b
    mov     r0, r4
    mov     r1, #0
    mov     r2, #0
    CALL    K_DRAW_FACE
    add     r4, r4, #1
    ldr     r0, [r9, #K_LINES_LEFT]
    ldr     r0, [r0]
    cmp     r0, #0
    bgt     5b
.Ldone:
    ldr     sp, [r9, #K_SP]
    add     sp, sp, #4
    pop     {r4-r11, lr}
    bx      lr

.Lleaf:
    mvn     r0, r0
    ldr     r1, [r12, #K_LEAF_FRAME]
    ldr     r2, [r12, #K_VIS_FRAME]
    ldrb    r1, [r1, r0]
    cmp     r1, r2
    bne     .Lup
    str     r0, [r12, #K_CUR]
    ldr     r1, [r12, #K_LEAVES]
    add     r0, r0, r0, lsl #1
    add     lr, r1, r0, lsl #3
    cmp     r11, #0
    beq     7f
    ldrh    r0, [lr, #18]
    cmp     r0, #FEW_MARKS
    bls     7f
    ldmib   lr, {r0, r2, r4}
    mov     r1, r0, asr #16
    mov     r0, r0, lsl #16
    mov     r0, r0, asr #16
    mov     r3, r2, asr #16
    mov     r2, r2, lsl #16
    mov     r2, r2, asr #16
    mov     r5, r4, asr #16
    mov     r4, r4, lsl #16
    mov     r4, r4, asr #16
    orr     lr, lr, #1
    b       .Lbox
.Lleaf_box_in_view:
    bic     lr, lr, #1
7:
    ldrh    r0, [lr, #16]
    ldrh    r1, [lr, #18]
    ldr     r2, [r12, #K_MARKS]
    ldr     r3, [r12, #K_FACE_FRAME]
    ldr     r4, [r12, #K_FRAME]
    add     r2, r2, r0, lsl #1
    cmp     r1, #0
    beq     9f
8:
    ldrh    r0, [r2], #2
    strb    r4, [r3, r0]
    subs    r1, r1, #1
    bne     8b
9:
    ldr     r0, [r12, #K_CUR]
    ldr     r1, [r12, #K_WATCH]
    ldrb    r1, [r1, r0, lsr #3]
    and     r2, r0, #7
    mov     r1, r1, lsr r2
    tst     r1, #1
    beq     .Lup
    mov     r9, r12
    CALL    K_LEAF_HERE
    mov     r12, r9
    ldr     r0, [r9, #K_LINES_LEFT]
    ldr     r0, [r0]
    cmp     r0, #0
    bgt     .Lup
    b       .Ldone
    .size walk_arm, . - walk_arm

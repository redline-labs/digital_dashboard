@@ load_store arm
    ldr r1, [r0, #4]
    ldr r2, [r0, #8]!
    ldr r3, [r0], #4
    strb r1, [r0, #-1]
    ldrsh r4, [r0, #2]
    ldrd r6, r7, [r0]
    stmdb sp!, {r1-r3, lr}
    ldmia sp!, {r8-r11}
    ldrh r12, [r0, -r5]

@@ ldm_pc_thumb arm
    ldm r1, {r2, pc}

@@ unaligned_load arm
    ldr r1, [r0]

@@ svc_call arm
    mov r0, #1
    svc #0x12
    mov r1, #2

@@ svc_return arm
    mov r5, lr
    movs pc, lr

@@ banked arm
    mov sp, #0x1000
    mov r8, #1
    cps #0x12
    mov sp, #0x2000
    cps #0x11
    mov r8, #2
    mov sp, #0x3000
    cps #0x13
    mov r9, sp
    mov r10, r8

@@ irq_handler arm
    mov r7, #7
    subs pc, lr, #4

@@ nops arm
    mov r0, #1
    mov r1, #2
    mov r2, #3

@@ mmu_on arm
    mcr p15, 0, r0, c2, c0, 0
    mcr p15, 0, r1, c3, c0, 0
    mrc p15, 0, r2, c1, c0, 0
    orr r2, r2, #1
    mcr p15, 0, r2, c1, c0, 0
    ldr r3, [r4]
    ldr r5, [r6]

@@ store_r1 arm
    str r1, [r0]

@@ load_r1 arm
    ldr r1, [r0]

@@ exclusives arm
    ldrex r1, [r0]
    strex r2, r3, [r0]
    strex r4, r3, [r0]
    ldrex r5, [r0]
    clrex
    strex r6, r3, [r0]

@@ vfp_add arm
    vadd.f32 s0, s1, s2

@@ vmrs_fpexc arm
    vmrs r0, fpexc

@@ neon_d64 arm
    vadd.i64 d0, d1, d2
    vsub.i64 d3, d1, d2
    vqadd.u64 d4, d1, d1
    vshr.s64 d5, d1, #4
    vabd.s32 d6, d7, d8
    vaba.s32 d9, d7, d8

@@ neon_ldst arm
    vld1.32 {d0-d1}, [r0]!
    vst1.8 {d2}, [r1]
    vld2.16 {d4-d7}, [r2]
    vld1.32 {d8[]}, [r3]
    vld1.16 {d9[2]}, [r3]
    vld3.8 {d10, d11, d12}, [r4], r5

@@ neon_align arm
    vld1.64 {d0}, [r0:64]

@@ cp15_ids arm
    mrc p15, 0, r0, c0, c0, 0
    mov r1, #1
    mcr p15, 2, r1, c0, c0, 0
    mrc p15, 1, r2, c0, c0, 0
    mov r1, #0
    mcr p15, 2, r1, c0, c0, 0
    mrc p15, 1, r3, c0, c0, 0
    mrc p15, 0, r4, c0, c0, 5

@@ it_block thumb
    movs r0, #0
    it eq
    moveq r1, #1
    ite ne
    movne r2, #2
    moveq r3, #3
    it eq
    mvneq r6, r0
    itt ne
    movne r4, #4
    addne r5, r5, #1

@@ thumb_bl_blx thumb
    bl 1f
    nop
1:  blx 2f
    nop
    .align 2
2:  .arm
    mov r9, #9

@@ tbb thumb
    tbb [pc, r0]
    .byte 2, 3, 4, 5
    movs r1, #1
    movs r2, #2
    movs r3, #3


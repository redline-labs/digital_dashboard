@@ locked_increment arm
    @ r0 = &lock, r1 = &counter, r2 = iterations
1:  ldrex r3, [r0]
    cmp r3, #0
    wfene
    bne 1b
    mov r3, #1
    strex r4, r3, [r0]
    cmp r4, #0
    bne 1b
    dmb
    ldr r5, [r1]
    add r5, r5, #1
    str r5, [r1]
    dmb
    mov r3, #0
    str r3, [r0]
    dsb
    sev
    subs r2, r2, #1
    bne 1b
2:  wfi
    b 2b

@@ unlocked_increment arm
    @ r1 = &counter, r2 = iterations
1:  ldr r5, [r1]
    add r5, r5, #1
    nop
    nop
    str r5, [r1]
    subs r2, r2, #1
    bne 1b
2:  wfi
    b 2b

@@ wait_for_flag arm
    @ r0 = &flag; sleeps in WFE until it is set
1:  ldr r1, [r0]
    cmp r1, #0
    wfeeq
    beq 1b
    mov r9, #9
2:  wfi
    b 2b

@@ set_flag arm
    @ r0 = &flag
    mov r1, #1
    str r1, [r0]
    dsb
    sev
2:  wfi
    b 2b

@@ patch_own_code arm
    @ r0 = the address of `target`, r1 = the instruction to put there; runs `target` once before and once after
    b 2f
1:  str r1, [r0]
2:  mov r2, #1
    add r3, r3, #1
    cmp r3, #2
    bne 1b
3:  b 3b

@@ sleep_then_count arm
    wfi
    add r6, r6, #1
1:  b 1b

@@ irq_handler_count arm
    add r7, r7, #1
    subs pc, lr, #4

@@ device_access arm
    @ r0 = the device window
    str r1, [r0]
    strb r2, [r0, #5]
    strh r3, [r0, #10]
    ldr r4, [r0, #16]
    ldrh r5, [r0, #18]
    ldr r6, [r0, #1]
1:  b 1b


@@ vfp_across_pages arm
    @ r0 = the last word of RAM, a device after it; the VFP enabled. Each transfer but the last crosses.
    vldr d0, [r0]
    vstr d1, [r0]
    vldmia r0, {s4-s5}
    vstmia r0, {d3}
    vldr s12, [r0]
1:  wfi
    b 1b

@@ vmsr_changes_how_vfp_runs arm
    @ s1 = 1.0, s2 = 2^-24 (a tie); r0 = the FPSCR with RMode = RP; r1 = 0 (FPEXC.EN clear)
    vadd.f32 s0, s1, s2
    vmsr fpscr, r0
    vadd.f32 s3, s1, s2
    vmsr fpexc, r1
    vadd.f32 s4, s1, s2
1:  wfi
    b 1b

@@ chain_after_eviction arm
    @ r4 = iterations; r5 = a `bx lr` whose block takes the chain table's slot of `loop`'s
    mov r2, #1
    bl loop            @ loop's block is translated (and run once)
    blx r5             @ the other is translated after it, into the same slot
    mov r2, r4
    bl loop            @ loop again, many times: each turn chains only if loop has its slot back
1:  wfi
    b 1b
    .org 0x20
loop:
    subs r2, r2, #1
    bne loop
    bx lr

@@ neon_structures_and_float arm
    @ r6, r7, r3: data; r2 = a post-index; r4 = misaligned for :64; q9, q10, d23, d24: operands (see the test).
    @ Twice: the first pass fills the software TLB, so the second takes the JIT's fast paths.
    mov r5, #2
2:  mov r0, r6
    mov r1, r7
    vld2.32 {d0-d3}, [r0]!
    vst1.8 {d4}, [r1], r2
    vld1.64 {d6-d7}, [r3:128]
    vld1.32 {d8}, [r4:64]          @ an alignment fault: the data abort returns past it
    vadd.f32 q8, q9, q10
    vmul.f32 d22, d23, d24
    subs r5, r5, #1
    bne 2b
1:  wfi
    b 1b

@@ msr_masks_and_modes arm
    @ an IRQ is pending, and masked on entry. Twice: the second pass runs chained blocks.
    mov r5, #2
2:  mrs r0, cpsr
    msr cpsr_f, #0x80000000
    msr cpsr_c, #0x93              @ Supervisor, still masked: nothing is taken
    add r1, r1, #1
    msr cpsr_c, #0x13              @ unmasked: the IRQ is taken before the next instruction
    add r2, r2, #1
    subs r5, r5, #1
    bne 2b
    msr cpsr_c, #0xDF              @ System mode: the User bank's SP
    mov r3, sp
    mrs r4, cpsr
    msr cpsr_c, #0xD0              @ User mode, still masked
    msr cpsr_c, #0x10              @ ignored: User mode cannot unmask
    mrs r10, cpsr
1:  wfi
    b 1b

@@ irq_handler_masks_return arm
    @ records r2 at the IRQ, and returns with IRQs masked, as the source stays asserted
    mov r8, r2
    add r7, r7, #1
    mrs r9, spsr
    orr r9, r9, #0x80
    msr spsr_cxsf, r9
    subs pc, lr, #4

@@ indirect_branches arm
    @ every kind of indirect branch a profile keeps or counts; r5 = the Thumb program's address | 1
    adr r4, 3f
    blx r4                         @ call; returns with bx lr
    adr r4, 4f
    blx r4                         @ call; returns with pop {pc}
    mov r0, #1
    add pc, pc, r0, lsl #2         @ jump table: entry 1
    b 1f
    b 1f                           @ entry 0
    b 2f                           @ entry 1
1:  wfi
    b 1b
2:  adr r1, 5f
    adr r2, 6f
    str r1, [r2]
    ldr pc, [r2]                   @ jump through memory
5:  bx r5                          @ jump to Thumb
3:  add r7, r7, #1
    bx lr
4:  push {r4, lr}
    add r7, r7, #1
    pop {r4, pc}
6:  .word 0

@@ indirect_thumb thumb
    movs r0, #2
    tbb [pc, r0]                   @ jump table: entry 2
1:  .byte (2f - 1b) / 2, (2f - 1b) / 2, (3f - 1b) / 2, 0
2:  wfi
    b 2b
3:  adds r7, #1
    b 2b

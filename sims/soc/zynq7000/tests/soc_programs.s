@@ timer_irq arm
    @ The private timer at a 2000-cycle period, counted by its interrupt at 0x20000.
    b reset
    b .
    b .
    b .
    b .
    b .
    b irq
    b .
reset:
    ldr sp, =0x2F000
    cps #0x12
    ldr sp, =0x2E000
    cps #0x13
    ldr r4, =0xF8F01000          @ distributor
    mov r0, #1
    str r0, [r4]                 @ ICDDCR: enable
    mov r0, #(1 << 29)
    str r0, [r4, #0x100]         @ ICDISER0: the private timer
    ldr r5, =0xF8F00100          @ CPU interface
    mov r0, #0xF8
    str r0, [r5, #4]             @ ICCPMR
    mov r0, #1
    str r0, [r5]                 @ ICCICR: enable
    ldr r6, =0xF8F00600          @ private timer
    ldr r0, =999
    str r0, [r6]                 @ load (and counter)
    mov r0, #7                   @ enable, auto-reload, IRQ
    str r0, [r6, #8]
    cpsie i
1:  wfi
    b 1b
irq:
    push {r0-r3}
    ldr r1, =0xF8F00100
    ldr r0, [r1, #0x0C]          @ ICCIAR
    cmp r0, #29
    bne 2f
    ldr r2, =0xF8F00600
    mov r3, #1
    str r3, [r2, #0x0C]          @ clear the event flag
    ldr r2, =0x20000
    ldr r3, [r2]
    add r3, r3, #1
    str r3, [r2]
2:  str r0, [r1, #0x10]          @ ICCEOIR
    pop {r0-r3}
    subs pc, lr, #4

@@ uart_echo arm
    @ UART0 echoes every byte it receives, from its RX trigger interrupt (SPI 59).
    b reset
    b .
    b .
    b .
    b .
    b .
    b irq
    b .
reset:
    ldr sp, =0x2F000
    cps #0x12
    ldr sp, =0x2E000
    cps #0x13
    ldr r4, =0xE0000000          @ UART0
    mov r0, #0x14
    str r0, [r4]                 @ CR: RX and TX enable
    mov r0, #1
    str r0, [r4, #0x20]          @ RXWM = 1
    str r0, [r4, #0x08]          @ IER: RTRIG
    ldr r4, =0xF8F01000
    mov r0, #1
    str r0, [r4]                 @ ICDDCR
    add r1, r4, #0x800
    strb r0, [r1, #59]           @ ICDIPTR: SPI 59 to CPU 0
    mov r0, #(1 << (59 - 32))
    str r0, [r4, #0x104]         @ ICDISER1
    ldr r5, =0xF8F00100
    mov r0, #0xF8
    str r0, [r5, #4]
    mov r0, #1
    str r0, [r5]
    cpsie i
1:  wfi
    b 1b
irq:
    push {r0-r3}
    ldr r1, =0xF8F00100
    ldr r0, [r1, #0x0C]
    ldr r2, =0xE0000000
3:  ldr r3, [r2, #0x2C]          @ SR
    tst r3, #2                   @ RX empty
    bne 4f
    ldr r3, [r2, #0x30]
    str r3, [r2, #0x30]
    b 3b
4:  mov r3, #1
    str r3, [r2, #0x14]          @ ISR: clear RTRIG
    str r0, [r1, #0x10]
    pop {r0-r3}
    subs pc, lr, #4

@@ release_and_sgi arm
    @ CPU 0 releases CPU 1 through the ROM's mailbox; CPU 1 enables its CPU interface and says so at 0x20004;
    @ CPU 0 then sends it SGI 3, whose acknowledge CPU 1 stores at 0x20008 (ID and source).
    b reset
    b .
    b .
    b .
    b .
    b .
    b irq
    b .
reset:
    ldr sp, =0x2F000
    cps #0x12
    ldr sp, =0x2E000
    cps #0x13
    ldr r4, =0xF8F01000
    mov r0, #1
    str r0, [r4]                 @ ICDDCR
    ldr r0, =0x20000
    ldr r1, =0x11111111
    str r1, [r0]                 @ CPU 0 ran
    ldr r0, =0xFFFFFFF0
    ldr r1, =cpu1
    str r1, [r0]
    dsb
    sev
    ldr r0, =0x20004
1:  ldr r1, [r0]
    cmp r1, #0
    beq 1b
    ldr r0, =0x00020003          @ ICDSGIR: CPU 1, SGI 3
    str r0, [r4, #0xF00]
2:  wfi
    b 2b
cpu1:
    ldr sp, =0x2D000
    cps #0x12
    ldr sp, =0x2C000
    cps #0x13
    ldr r5, =0xF8F00100
    mov r0, #0xF8
    str r0, [r5, #4]
    mov r0, #1
    str r0, [r5]
    mrc p15, 0, r1, c0, c0, 5    @ MPIDR
    ldr r0, =0x20004
    str r1, [r0]
    cpsie i
3:  wfi
    b 3b
irq:
    push {r0-r3}
    ldr r1, =0xF8F00100
    ldr r0, [r1, #0x0C]
    ldr r2, =0x20008
    str r0, [r2]
    str r0, [r1, #0x10]
    pop {r0-r3}
    subs pc, lr, #4

@@ global_timer_irq arm
    @ The global timer's comparator in auto-increment, every 5000 counts, counted at 0x20000.
    b reset
    b .
    b .
    b .
    b .
    b .
    b irq
    b .
reset:
    ldr sp, =0x2F000
    cps #0x12
    ldr sp, =0x2E000
    cps #0x13
    ldr r4, =0xF8F01000
    mov r0, #1
    str r0, [r4]
    mov r0, #(1 << 27)
    str r0, [r4, #0x100]
    ldr r5, =0xF8F00100
    mov r0, #0xF8
    str r0, [r5, #4]
    mov r0, #1
    str r0, [r5]
    ldr r6, =0xF8F00200          @ global timer
    ldr r0, =5000
    str r0, [r6, #0x10]          @ comparator
    str r0, [r6, #0x18]          @ auto-increment
    mov r0, #0
    str r0, [r6, #0x14]
    mov r0, #0xF                 @ enable, comparator, IRQ, auto-increment
    str r0, [r6, #0x08]
    cpsie i
1:  wfi
    b 1b
irq:
    push {r0-r3}
    ldr r1, =0xF8F00100
    ldr r0, [r1, #0x0C]
    cmp r0, #27
    bne 2f
    ldr r2, =0xF8F00200
    mov r3, #1
    str r3, [r2, #0x0C]
    ldr r2, =0x20000
    ldr r3, [r2]
    add r3, r3, #1
    str r3, [r2]
2:  str r0, [r1, #0x10]
    pop {r0-r3}
    subs pc, lr, #4

@@ write_magic arm
    @ Writes 0x600D600D at 0x20000 (a minimal image for the ROM tests) and sleeps.
    ldr r0, =0x20000
    ldr r1, =0x600D600D
    str r1, [r0]
1:  wfi
    b 1b

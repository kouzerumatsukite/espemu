/* hwtest_system: own vector table (VECBASE) for the exception / interrupt latency tests.
 * Window overflow/underflow handlers are the standard Xtensa sequences (same as the ROM's, copied
 * from src/esp32/rom/vectors.S). Level 1 interrupts and SYSCALL arrive at the user vector (PS.UM=1).
 * Every handler first saves a0 in EXCSAVEn, then latches ccount into EXCSAVE6 (the value the C code
 * reads back), so "latency" includes that one WSR. CCOMPAREn is rewritten to clear its interrupt. */
    .section .vectors, "ax"
    .align 1024
    .global hwt_vectors
hwt_vectors:
    .org 0x00
_WindowOverflow4:
    s32e a0, a5, -16
    s32e a1, a5, -12
    s32e a2, a5, -8
    s32e a3, a5, -4
    rfwo
    .org 0x40
_WindowUnderflow4:
    l32e a0, a5, -16
    l32e a1, a5, -12
    l32e a2, a5, -8
    l32e a3, a5, -4
    rfwu
    .org 0x80
_WindowOverflow8:
    s32e a0, a9, -16
    l32e a0, a1, -12
    s32e a1, a9, -12
    s32e a2, a9, -8
    s32e a3, a9, -4
    s32e a4, a0, -32
    s32e a5, a0, -28
    s32e a6, a0, -24
    s32e a7, a0, -20
    rfwo
    .org 0xC0
_WindowUnderflow8:
    l32e a1, a9, -12
    l32e a0, a9, -16
    l32e a7, a1, -12
    l32e a2, a9, -8
    l32e a4, a7, -32
    l32e a3, a9, -4
    l32e a5, a7, -28
    l32e a6, a7, -24
    l32e a7, a7, -20
    rfwu
    .org 0x100
_WindowOverflow12:
    s32e a0, a13, -16
    l32e a0, a1, -12
    s32e a1, a13, -12
    s32e a2, a13, -8
    s32e a3, a13, -4
    s32e a4, a0, -48
    s32e a5, a0, -44
    s32e a6, a0, -40
    s32e a7, a0, -36
    s32e a8, a0, -32
    s32e a9, a0, -28
    s32e a10, a0, -24
    s32e a11, a0, -20
    rfwo
    .org 0x140
_WindowUnderflow12:
    l32e a1, a13, -12
    l32e a0, a13, -16
    l32e a11, a1, -12
    l32e a2, a13, -8
    l32e a4, a11, -48
    l32e a8, a11, -32
    l32e a3, a13, -4
    l32e a5, a11, -44
    l32e a6, a11, -40
    l32e a7, a11, -36
    l32e a9, a11, -28
    l32e a10, a11, -24
    l32e a11, a11, -20
    rfwu
    .org 0x180
    .org 0x1C0                      /* level 3: ccompare1 = INT15 */
    wsr     a0, excsave3
    rsr     a0, ccount
    wsr     a0, excsave6
    wsr     a0, ccompare1
    movi    a0, 0
    wsr     a0, intenable           /* a level-triggered peripheral source stays asserted until C clears it */
    rsync
    rsr     a0, excsave3
    rfi     3
    .org 0x240                      /* level 5: ccompare2 = INT16 */
    wsr     a0, excsave5
    rsr     a0, ccount
    wsr     a0, excsave6
    wsr     a0, ccompare2
    rsr     a0, excsave5
    rfi     5
    .org 0x300                      /* kernel vector, same as user (in case PS.UM is clear) */
    j       hwt_user_vec
    .org 0x340
hwt_user_vec:                       /* level 1: ccompare0 = INT6 (cause 4) or SYSCALL (cause 1) */
    wsr     a0, excsave1
    rsr     a0, ccount
    wsr     a0, excsave6
    rsr     a0, exccause
    beqi    a0, 4, 1f
    rsr     a0, epc1                /* SYSCALL: skip the 3-byte instruction */
    addi    a0, a0, 3
    wsr     a0, epc1
    rsr     a0, excsave1
    rfe
1:  wsr     a0, ccompare0
    rsr     a0, excsave1
    rfe
    .org 0x400

/* winchain(depth): chain of CALL8 / ENTRY / RETW, depth+1 frames; spills once past 7 live frames */
    .section .iram1, "ax"
    .align 4
    .global winchain
winchain:
    entry   a1, 32
    beqz    a2, 1f
    addi    a10, a2, -1
    call8   winchain
1:  retw.n

/* APP CPU body for the contention test: plain registers only, no windows, no stack. */
    .align 4
    .global core1_main
core1_main:
    movi    a4, c1_mode
    movi    a2, c1_alive
    movi    a3, 1
    s32i    a3, a2, 0
    memw
    movi    a8, c1_scratch
    movi    a9, 0x3FF4001C
    movi    a10, 0x3FF00FFC
1:  l32i    a6, a4, 0
    beqi    a6, 1, 2f
    beqi    a6, 2, 3f
    beqi    a6, 3, 4f
    j       1b
2:  .rept 8
    s32i    a6, a8, 0
    l32i    a7, a8, 4
    .endr
    j       1b
3:  .rept 8
    l32i    a7, a9, 0
    .endr
    j       1b
4:  .rept 8
    l32i    a7, a10, 0
    .endr
    j       1b

/* hwtest_cycles: CCOUNT timing of single instruction classes on the classic ESP32 (PRO CPU).
 * Each bench_<name>(iters, dram_ptr, iram_ptr, drom_ptr) runs a zero-overhead LOOP of `iters`
 * iterations whose body repeats the tested sequence 8 times, and returns the CCOUNT difference.
 * The body ends with one nop.n. hwtest_cycles.c subtracts the empty loop and divides by 8 * iters.
 * Registers: a2 iters, a3 DRAM buffer, a4 IRAM word, a5 DROM buffer, a6 GPIO base, a7 DPORT reg.
 * Everything here runs from IRAM (no cache effects) unless the name says flash. */
    .literal_position

.macro BENCH name, section, setup, body
    .section \section\().\name, "ax"
    .literal_position
    .global bench_\name
    .type bench_\name, @function
    .align 4
bench_\name:
    entry   a1, 48
    s32i    a0, a1, 0            /* call0_ret overwrites a0 */
    movi    a6, 0x3FF44000
    movi    a7, 0x3FF0003C
    movi    a11, 1
    movi    a12, 3
    movi    a13, 5
    movi    a14, 0
    movi    a15, 0
    \setup
    rsync
    rsr.ccount a9
    s32i    a9, a1, 4            /* CALL8 targets overwrite a9 (their a1) */
    loop    a2, 9f
    .rept 8
    \body
    .endr
    nop.n                /* a branch or call may not end a zero-overhead loop */
9:
    rsr.ccount a10
    l32i    a9, a1, 4
    sub     a2, a10, a9
    l32i    a0, a1, 0
    retw.n
    .size bench_\name, . - bench_\name
.endm

#define I .iram1
#define F .text

    BENCH empty,        I, "", "nop.n"
    BENCH add_dep,      I, "", "add.n a11, a11, a12"
    BENCH add_indep,    I, "", "add.n a11, a12, a13"
    BENCH load_use,     I, "", "l32i a11, a3, 0; add.n a12, a11, a11"
    BENCH load_indep,   I, "", "l32i a11, a3, 0; add.n a12, a13, a13"
    BENCH load_chase,   I, "s32i a3, a3, 0", "l32i a3, a3, 0"
    BENCH store,        I, "", "s32i a11, a3, 4"
    BENCH load8,        I, "", "l8ui a11, a3, 1; add.n a12, a13, a13"
    BENCH mull_dep,     I, "", "mull a11, a11, a12"
    BENCH mull_indep,   I, "", "mull a11, a12, a13"
    BENCH muluh_dep,    I, "", "muluh a11, a11, a12"
    BENCH mul16_dep,    I, "", "mul16u a11, a11, a12"
    BENCH quou_small,   I, "movi a12, 100; movi a13, 7", "quou a11, a12, a13"
    BENCH quou_big,     I, "movi a12, -1; movi a13, 3", "quou a11, a12, a13"
    BENCH quos_dep,     I, "movi a11, 1000000; movi a13, 1", "quos a11, a11, a13"
    BENCH remu,         I, "movi a12, -1; movi a13, 10", "remu a11, a12, a13"
    BENCH br_taken,     I, "", "beq a12, a12, 1f; 1:"
    BENCH br_nottaken,  I, "", "bne a12, a12, 1f; 1:"
    BENCH bnez_taken,   I, "", "bnez.n a12, 1f; 1:"
    BENCH jump,         I, "", "j 1f; 1:"
    BENCH call0_ret,    I, "", "call0 leaf0"
    BENCH call8_retw,   I, "", "call8 leaf8"
    BENCH callx8_retw,  I, "movi a13, leaf8", "callx8 a13"
    BENCH l32r_iram,    I, "", "movi a11, 0x12345678; add.n a12, a13, a13"
    BENCH iram_load,    I, "", "l32i a11, a4, 0; add.n a12, a13, a13"
    BENCH drom_hit,     I, "", "l32i a11, a5, 0; add.n a12, a13, a13"
    BENCH drom_stride,  I, "", "l32i a11, a5, 0; addi a5, a5, 32"
    BENCH flash_add,    F, "", "add.n a11, a12, a13"
    BENCH flash_call8,  F, "", "call8 leaf8"
    BENCH gpio_read,    I, "", "l32i a11, a6, 0x3c; add.n a12, a13, a13"
    BENCH gpio_write,   I, "", "s32i a15, a6, 8"
    BENCH gpio_wr_memw, I, "", "s32i a15, a6, 8; memw"
    BENCH dport_read,   I, "", "l32i a11, a7, 0; add.n a12, a13, a13"
    BENCH s32c1i,       I, "wsr.scompare1 a14; s32i a14, a3, 8", "s32c1i a11, a3, 8"
    BENCH fadd_dep,     I, "float.s f1, a11, 0; float.s f2, a12, 0", "add.s f1, f1, f2"
    BENCH fadd_indep,   I, "float.s f1, a11, 0; float.s f2, a12, 0", "add.s f3, f1, f2"
    BENCH fmul_dep,     I, "float.s f1, a11, 0; float.s f2, a11, 0", "mul.s f1, f1, f2"
    BENCH fmadd_dep,    I, "float.s f1, a11, 0; float.s f2, a14, 0; float.s f3, a13, 0", "madd.s f1, f2, f3"
    BENCH lsi_use,      I, "", "lsi f1, a3, 0; add.s f2, f1, f1"
    BENCH float_s,      I, "", "float.s f1, a12, 0"
    BENCH trunc_s,      I, "float.s f1, a12, 0", "trunc.s a11, f1, 0"

    .section .iram1.leaf, "ax"
    .align 4
    .global leaf0
leaf0:
    ret.n
    .align 4
    .global leaf8
leaf8:
    entry a1, 16
    retw.n

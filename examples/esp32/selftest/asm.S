/* selftest helpers in assembly: CALL4 / CALL12 chains, LOOPNEZ / LOOPGTZ with no iterations, S32C1I. */
    .section .iram1.asm, "ax"
    .literal_position

    /* int depth4(int n): recursion with CALL4, returns n */
    .global depth4
    .align 4
depth4:
    entry a1, 32
    beqz a2, 1f
    addi a6, a2, -1
    call4 depth4
    addi a2, a6, 1
1:  retw.n

    /* int depth12(int n): recursion with CALL12, returns n */
    .global depth12
    .align 4
depth12:
    entry a1, 48
    beqz a2, 1f
    addi a14, a2, -1
    call12 depth12
    addi a2, a14, 1
1:  retw.n

    /* int loops(int n): LOOPNEZ and LOOPGTZ with n iterations; returns the sum of both counts */
    .global loops
    .align 4
loops:
    entry a1, 32
    movi a3, 0
    loopnez a2, 1f
    addi a3, a3, 1
1:  loopgtz a2, 2f
    addi a3, a3, 1
2:  mov a2, a3
    retw.n

    /* int gtz(int n): LOOPGTZ alone (n <= 0 skips the body); returns the count */
    .global gtz
    .align 4
gtz:
    entry a1, 32
    movi a3, 0
    loopgtz a2, 1f
    addi a3, a3, 1
1:  mov a2, a3
    retw.n

    /* uint32_t cas(uint32_t *p, uint32_t expect, uint32_t val): S32C1I, returns the old value */
    .global cas
    .align 4
cas:
    entry a1, 32
    wsr.scompare1 a3
    s32c1i a4, a2, 0
    mov a2, a4
    retw.n

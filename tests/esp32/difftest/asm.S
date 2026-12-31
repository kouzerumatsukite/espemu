/* difftest helpers: zero-overhead loops, windowed call chains of every increment, MOVSP. */
    .text
    .literal_position
    .align 4
    .global loopsum
loopsum:                       /* sum 1..n with LOOPNEZ */
    entry a1, 32
    movi a3, 0
    movi a4, 0
    loopnez a2, 1f
    addi a4, a4, 1
    add a3, a3, a4
1:  mov a2, a3
    retw.n

    .align 4
    .global loopnest
loopnest:                      /* nested: LOOPGTZ inside a software loop; the inner loop's LEND is also a branch target */
    entry a1, 32
    movi a3, 0
    mov a5, a2
    beqz a5, 3f
2:  movi a6, 3
    loopgtz a6, 1f
    addx2 a3, a3, a5
    addi a3, a3, 1
1:  addi a5, a5, -1
    bnez a5, 2b
3:  mov a2, a3
    retw.n

    .align 4
    .global looptail
looptail:                      /* loop whose last instruction is a taken branch and one that is a 2-byte instruction */
    entry a1, 32
    movi a3, 0
    loop a2, 1f
    addi.n a3, a3, 3
    bnez a3, 1f
    addi a3, a3, 100
1:  addi.n a3, a3, 1
    mov a2, a3
    retw.n

    .align 4
    .global callchain          /* CALL4 recursion: window overflows spill 4-register frames */
callchain:
    entry a1, 32
    beqz a2, 1f
    addi a6, a2, -1
    call4 callchain
    addx2 a2, a6, a2
    retw.n
1:  movi a2, 7
    retw.n

    .align 4
    .global call8chain
call8chain:
    entry a1, 32
    beqz a2, 1f
    addi a10, a2, -1
    call8 call8chain
    add a2, a10, a2
    retw.n
1:  movi a2, 5
    retw.n

    .align 4
    .global call12chain
call12chain:
    entry a1, 48
    beqz a2, 1f
    addi a14, a2, -1
    call12 call12chain
    xor a2, a14, a2
    retw.n
1:  movi a2, 9
    retw.n

    .align 4
    .global movsp_test         /* alloca-style stack adjustment inside a deep chain */
movsp_test:
    entry a1, 32
    beqz a2, 1f
    addi a6, a2, -1
    addi a3, a1, -32
    movsp a1, a3
    call4 movsp_test
    addi a1, a1, 32
    add a2, a6, a2
    retw.n
1:  movi a2, 11
    retw.n

    .align 4
    .global movsp_probe        /* MOVSP with another frame live: raises Alloca (cause 5) and is skipped */
movsp_probe:
    entry a1, 32
    addi a3, a1, -16
    movsp a1, a3
    movi a2, 0x77
    retw.n

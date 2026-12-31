/* difftest exception/interrupt vectors: every entry appends (cause, epc, excvaddr, ps) to exlog, clears what it can, and returns.
   exskip is added to EPC1 on a general exception so the faulting instruction is skipped (0 for interrupts). */
    .section .vecs, "ax"
    .align 4
    .global dt_vectors
dt_vectors:
    .skip 0x180
    .org dt_vectors + 0x180
    wsr.excsave2 a0
    j h_lvl2
    .org dt_vectors + 0x1C0
    wsr.excsave3 a0
    j h_lvl3
    .org dt_vectors + 0x200
    wsr.excsave4 a0
    j h_lvl4
    .org dt_vectors + 0x240
    wsr.excsave5 a0
    j h_lvl5
    .org dt_vectors + 0x300
    wsr.excsave1 a0
    j h_gen
    .org dt_vectors + 0x340
    wsr.excsave1 a0
    j h_gen
    .org dt_vectors + 0x3C0
    wsr.excsave1 a0
    j h_double
    .org dt_vectors + 0x400

    .text
    .align 4
    .literal_position
    .global exlog, exidx, exskip, exsave
/* log one record: a2 = cause, a3 = epc, a4 = vaddr, a5 = ps (all already loaded); clobbers a6 a7 */
.macro LOGREC
    movi a6, exidx
    l32i a7, a6, 0
    slli a0, a7, 4
    movi a6, exlog
    add a6, a6, a0
    s32i a2, a6, 0
    s32i a3, a6, 4
    s32i a4, a6, 8
    s32i a5, a6, 12
    movi a6, exidx
    addi a7, a7, 1
    s32i a7, a6, 0
.endm
.macro SAVE
    movi a0, exsave
    s32i a2, a0, 0
    s32i a3, a0, 4
    s32i a4, a0, 8
    s32i a5, a0, 12
    s32i a6, a0, 16
    s32i a7, a0, 20
.endm
.macro RESTORE
    movi a0, exsave
    l32i a2, a0, 0
    l32i a3, a0, 4
    l32i a4, a0, 8
    l32i a5, a0, 12
    l32i a6, a0, 16
    l32i a7, a0, 20
.endm
/* a5 := length (2 or 3) of the instruction at address a3 (instruction RAM is read in aligned words); clobbers a6 a7 */
.macro INSNLEN reg
    movi a6, -4
    and a6, \reg, a6
    l32i a6, a6, 0
    ssa8l \reg
    srl a6, a6
    extui a6, a6, 3, 1
    movi a5, 3
    sub a5, a5, a6
.endm
/* disarm the three timer comparators (clears pending timer interrupts) and software interrupts that are pending */
.macro DISARM
    rsr.ccount a2
    movi a3, 0x40000000
    add a2, a2, a3
    wsr.ccompare0 a2
    wsr.ccompare1 a2
    wsr.ccompare2 a2
    rsr.interrupt a2
    movi a3, 0x20000080
    and a2, a2, a3
    wsr.intclear a2
.endm

    .align 4
h_gen:
    SAVE
    rsr.exccause a2
    rsr.epc1 a3
    rsr.excvaddr a4
    rsr.ps a5
    LOGREC
    rsr.exccause a2
    movi a3, 4
    beq a2, a3, 1f              /* level-1 interrupt: do not skip */
    rsr.epc1 a3
    movi a4, exskip
    l32i a4, a4, 0
    beqz a4, 3f
    INSNLEN a3
    add a3, a3, a5
    wsr.epc1 a3
3:  j 2f
1:  DISARM
2:  RESTORE
    rsr.excsave1 a0
    rfe

    .align 4
h_double:
    SAVE
    rsr.exccause a2
    rsr.depc a3
    rsr.excvaddr a4
    rsr.ps a5
    addi a2, a2, 0x200
    LOGREC
    rsr.depc a3                 /* resume after the faulting instruction in the double-exception test */
    INSNLEN a3
    add a3, a3, a5
    wsr.depc a3
    RESTORE
    rsr.excsave1 a0
    rfde

.macro LVL n
    .align 4
h_lvl\n:
    SAVE
    movi a2, 0x100 + \n
    rsr.epc\n a3
    rsr.interrupt a4
    rsr.eps\n a5
    LOGREC
    DISARM
    RESTORE
    rsr.excsave\n a0
    rfi \n
.endm
    LVL 2
    LVL 3
    LVL 4
    LVL 5

    .bss
    .align 16
exlog:  .space 16 * 64
exidx:  .space 4
exskip: .space 4
exsave: .space 32

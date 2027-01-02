// Classic ESP32 (Xtensa LX6, PRO CPU only) emulator with a cycle cost model.
// Separate from the ESP8266 emulator (src/*.c): own state, memory map and CLI (build/esp32emu).
// All timing numbers live in the cost table (struct x32_costs); defaults are inferred until a
// board run (examples/esp32/hwtest_cycles) confirms them. See docs/ESP32.md.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

// ---- Memory map (ESP32 TRM v4.x, section 1.3 "System and Memory") ----
#define X32_ROM0_BASE   0x40000000u   // internal ROM on the instruction bus: ROM0 (384 KiB) + ROM1 code at 0x40060000. Ours: vectors + C stubs.
#define X32_ROM0_SIZE   0x00070000u
#define X32_ROM1_BASE   0x3FF90000u   // 64 KiB internal ROM 1 (data bus)
#define X32_ROM1_SIZE   0x00010000u
#define X32_SRAM0_BASE  0x40070000u   // 192 KiB SRAM0, instruction bus (first 64 KiB can be flash cache)
#define X32_SRAM0_SIZE  0x00030000u
#define X32_DRAM_BASE   0x3FFAE000u   // SRAM2 (200 KiB) + SRAM1 (128 KiB) on the data bus, contiguous
#define X32_DRAM_SIZE   0x00052000u
#define X32_SRAM1_DBASE 0x3FFE0000u   // SRAM1 on the data bus ...
#define X32_SRAM1_IBASE 0x400A0000u   // ... and on the instruction bus (word order reversed)
#define X32_SRAM1_SIZE  0x00020000u
#define X32_RTCF_DBASE  0x3FF80000u   // 8 KiB RTC FAST memory, data bus (PRO CPU)
#define X32_RTCF_IBASE  0x400C0000u   // same memory, instruction bus
#define X32_RTCF_SIZE   0x00002000u
#define X32_RTCS_BASE   0x50000000u   // 8 KiB RTC SLOW memory
#define X32_RTCS_SIZE   0x00002000u
#define X32_DROM_BASE   0x3F400000u   // flash, data bus, 4 MiB through the MMU (64 KiB pages, entries 0..63)
#define X32_DROM_SIZE   0x00400000u
#define X32_IROM_BASE   0x40000000u   // flash, instruction bus: MMU entries 64..255 cover 0x40000000..0x40BFFFFF
#define X32_IROM_LO     0x400C2000u   // first address that is flash rather than ROM/SRAM/RTC
#define X32_IROM_HI     0x40C00000u
#define X32_PERI_BASE   0x3FF00000u   // DPORT + APB peripherals
#define X32_PERI_SIZE   0x00080000u
#define X32_AHB_BASE    0x60000000u   // AHB alias of 0x3FF40000.. (UART FIFOs etc.)
#define X32_AHB_SIZE    0x00040000u

// ---- PS fields ----
#define X32_PS_INTLEVEL 0x0000000Fu
#define X32_PS_EXCM     0x00000010u
#define X32_PS_UM       0x00000020u
#define X32_PS_OWB_SH   8
#define X32_PS_OWB      0x00000F00u
#define X32_PS_CALLINC_SH 16
#define X32_PS_CALLINC  0x00030000u
#define X32_PS_WOE      0x00040000u

// ---- Exception causes ----
enum {
    X32_EXC_ILLEGAL = 0, X32_EXC_SYSCALL = 1, X32_EXC_IFETCH_ERR = 2, X32_EXC_LOADSTORE_ERR = 3,
    X32_EXC_LEVEL1_INT = 4, X32_EXC_ALLOCA = 5, X32_EXC_DIV0 = 6, X32_EXC_PRIV = 8, X32_EXC_UNALIGNED = 9,
    X32_EXC_IFETCH_PROHIB = 20, X32_EXC_LOAD_PROHIB = 28, X32_EXC_STORE_PROHIB = 29,
    X32_EXC_CP0_DISABLED = 32,
};

// Cost categories: where the cycles of an instruction went (profiler columns).
enum x32_cat {
    X32_C_ISSUE = 0,   // the instruction's own issue cycles
    X32_C_INTERLOCK,   // waiting for an operand (load-use, multiply, FPU latency)
    X32_C_BRANCH,      // taken branch / jump / call / return refetch
    X32_C_IFETCH,      // instruction cache miss (flash line refill)
    X32_C_DFETCH,      // data load from flash that missed the cache
    X32_C_PERIPH,      // peripheral register access, store-buffer drain (MEMW, back-to-back MMIO stores)
    X32_C_DIV,         // integer divide
    X32_C_EXC,         // exception / interrupt entry
    X32_C_ROM,         // ROM functions run as C (ets_printf, SPIRead, ets_delay_us ...)
    X32_C_N
};

// Cycle cost table. Every field is in CPU cycles unless named *_apb (APB cycles) or *_ns.
// Defaults are inferred from the Xtensa LX6 5-stage pipeline (I R E M W); each one is a
// row in hwtest_cycles so a board run can replace it. Loaded with --cycle-model FILE.
typedef struct {
    uint32_t load_lat;        // load result ready this many cycles after issue (2 = 1 stall on immediate use)
    uint32_t mul_lat;         // MULL / MUL16 latency
    uint32_t mulh_lat;        // MULUH / MULSH latency
    uint32_t div_cycles;      // QUOU/QUOS/REMU/REMS total issue cycles
    uint32_t fp_lat;          // ADD.S/SUB.S/MUL.S/MADD.S/MSUB.S/conversions latency
    uint32_t fp_load_lat;     // LSI/LSX latency
    uint32_t fp_div_lat;      // DIV0.S/RECIP0.S/SQRT0.S/RSQRT0.S/NEXP01.S/DIVN.S/MADDN.S latency
    uint32_t taken_branch;    // extra cycles for a taken conditional branch
    uint32_t jump;            // extra cycles for J
    uint32_t jumpx;           // extra cycles for JX / RET / RETW (register target)
    uint32_t call;            // extra cycles for CALL0/4/8/12
    uint32_t callx;           // extra cycles for CALLX0/4/8/12
    uint32_t loop_insn;       // extra cycles of LOOP/LOOPNEZ/LOOPGTZ itself
    uint32_t loop_back;       // extra cycles when a zero-overhead loop jumps back
    uint32_t entry;           // extra cycles of ENTRY
    uint32_t exc_entry;       // extra cycles to enter an exception / interrupt vector
    uint32_t rfe;             // extra cycles of RFE/RFWO/RFWU/RFI
    uint32_t s32c1i;          // extra cycles of S32C1I
    uint32_t iram_load;       // extra cycles for a data load from IRAM (instruction bus)
    uint32_t dport_load;      // extra cycles for a load from DPORT (0x3FF00000..0x3FF3FFFF)
    uint32_t periph_load_apb; // load from an APB peripheral (0x3FF40000.., 0x60000000..): APB cycles
    uint32_t periph_store_apb;// APB bus busy per peripheral store (later MMIO accesses and MEMW wait for it)
    uint32_t cache_hit;       // extra cycles for an instruction fetch that hits the cache
    uint32_t cache_hit_data;  // extra cycles for a data load that hits the cache (flash or PSRAM)
    uint32_t cache_miss;      // fixed extra cycles per refill on top of the SPI line read
    uint32_t cache_size;      // bytes (PRO CPU cache)
    uint32_t cache_ways;
    uint32_t cache_line;      // bytes
    uint32_t rtcf_load;       // extra cycles for a load from RTC FAST memory (0x3FF80000)
    uint32_t rtcs_load_apb;   // load from RTC SLOW memory (0x50000000): APB cycles
    uint32_t rom_load;        // extra cycles for a data load from ROM (0x3FF90000, 0x40000000)
    uint32_t psram_mhz;       // PSRAM SPI clock for cache refills and stores (40 or 80)
    uint32_t psram_miss;      // fixed extra cycles per PSRAM transfer on top of the SPI time
    uint32_t psram_wb;        // 0: PSRAM stores are written through (no allocate); 1: write-back, write-allocate
    uint32_t rtc_load_ns;     // load from an RTC_CNTL / RTCIO / SENS register: nanoseconds (board: the same time at 80 and 240 MHz)
    uint32_t rtc_store_ns;    // store to an RTC register or to RTC SLOW memory: nanoseconds the CPU waits
    uint32_t memw_extra;      // extra cycles of MEMW on top of waiting for the peripheral store buffer
    uint32_t rsil_extra;      // extra cycles of RSIL
    uint32_t rom_call;        // cycles charged for a C-implemented ROM function call (plus its own time)
    uint32_t rom_printf_char; // cycles per character in ets_printf (plus UART FIFO waits)
} x32_costs;

extern x32_costs X32C, X32C_lo, X32C_hi;   // X32C is the one in use: the 80 MHz table below 160 MHz, the 240 MHz one from 160 MHz
void x32_costs_default(x32_costs *c);
void x32_costs_default_hi(x32_costs *c);
int  x32_costs_load(x32_costs *c, const char *path);   // "name value" lines, # comments; 0 ok, -1 error
void x32_costs_print(FILE *f, const x32_costs *c);

// ---- CPU state ----
typedef struct {
    uint32_t ar[64];          // physical address registers (64, windowed)
    uint32_t wb, ws;          // WINDOWBASE (0..15), WINDOWSTART (16 bits)
    uint32_t pc;
    uint32_t sar, ps, vecbase, exccause, excvaddr, depc;
    uint32_t epc[8], eps[8], excsave[8];   // index 1..7
    uint32_t lbeg, lend, lcount;
    uint32_t litbase, scompare1, threadptr, debugcause, cpenable, atomctl;
    uint32_t intenable, intpend;           // INTERRUPT bits latched by software / timers
    uint32_t ccompare[3];
    uint32_t ccount_adj;                   // CCOUNT = (uint32_t)cycles + ccount_adj
    uint32_t fr[16];                       // FP registers (raw float bits)
    uint32_t br;                           // boolean registers b0..b15
    uint32_t fcr, fsr;
    uint32_t misc[4];
    uint32_t acc_lo, acc_hi, m[4];         // MAC16 state
    uint32_t sr_other[256];
    int waiting;
} x32_cpu_t;

typedef struct {
    uint64_t cycles;          // CPU cycles since power-on (CCOUNT low 32 bits)
    uint64_t insns;
    uint64_t tick;            // time in 1/480 us (480 MHz) ticks
    uint32_t tpc;             // ticks per CPU cycle, whole part (2 at 240 MHz, 3 at 160, 6 at 80, 12 at 40)
    uint32_t tpc_fp;          // ticks per CPU cycle in 16.16 fixed point: not a whole number below 40 MHz (8.5 MHz RC: 56.47)
    uint32_t tfrac;           // fraction of a tick carried between instructions (16 bits)
    uint32_t cpu_khz, apb_khz;// exact clocks in kHz (XTAL / n, the RC fast clock); cpu_mhz / apb_mhz below are these rounded to MHz
    uint32_t cpu_mhz, apb_mhz, xtal_mhz;
    uint32_t flash_ref_apb_khz; // APB clock at which flash_mhz holds: the flash SPI clock is APB / divider, so it follows APB (0 = fixed)
    uint64_t apb_busy_until;  // CPU cycle at which the peripheral bus is free (store buffer drained)
    uint64_t rdy[64];         // scoreboard: cycle at which physical AR[i] is ready
    uint64_t frdy[16];        // ... FR[i]
    uint64_t brdy;            // ... any boolean register
    uint64_t accrdy;          // ... MAC16 accumulator (RSR ACCLO/ACCHI waits for it)
    uint64_t cat[X32_C_N];    // cycles per category (whole run)
    int stop;                 // nonzero: stop running (1 halt, 2 limit, 3 quit, 4 reset requested: main reboots the chip)
    int reboot_cause;         // ROM reset reason (rst:0x..) for stop == 4
    const char *stop_why;
    bool trace;               // --trace: one line per instruction to stderr
    uint64_t trace_left;
    bool strict;              // unknown ROM call halts (default: halts too, with a message)
    uint32_t ticks_per_us_rom;// ROM g_ticks_per_us_pro (ets_update_cpu_frequency_rom)

    uint8_t *flash; uint32_t flash_size;
    bool rom_boot;            // image has its app at flash 0x1000 (no second-stage bootloader): the ROM loads it, CPU stays on XTAL (40 MHz)
    int flash_lines;          // SPI data lines for cache refills: 1 (DOUT/DIO data on 2? see costs), 2 (DIO/DOUT), 4 (QIO/QOUT)
    int flash_addr_lines;     // address phase lines (1 for DOUT/QOUT, 2 DIO, 4 QIO)
    int flash_mhz;            // SPI flash clock
    int flash_dummy;          // dummy clocks of the read command
    uint16_t mmu[384];        // PRO CPU flash MMU table (0x3FF10000): virtual 64 KiB page -> flash page, 0x100 = invalid. Entries 0..63 DROM, 64..255 instruction bus
    bool cache_on;
    uint32_t entry;           // image entry point
    int core;                 // core whose state is in X / XE right now: X32_PRO or X32_APP (smp32.c)
    int smp;                  // 1 once the APP CPU has been started: WAITI no longer halts, x32_run_smp interleaves the cores
    unsigned smp_quantum;     // cycles a core runs ahead of the other before they swap (default 32)
} x32_emu_t;

extern x32_cpu_t X;
extern x32_emu_t XE;
extern uint8_t x32_rom0[X32_ROM0_SIZE], x32_rom1[X32_ROM1_SIZE], x32_sram0[X32_SRAM0_SIZE], x32_dram[X32_DRAM_SIZE];
extern uint8_t x32_rtcf[X32_RTCF_SIZE], x32_rtcs[X32_RTCS_SIZE];

// cpu32.c
void x32_cpu_reset(void);
void x32_run(uint64_t max_cycles);               // run until XE.stop or cycles reach max_cycles
void x32_step(void);                             // one instruction (or one HLE ROM call)
uint32_t x32_ccount(void);
static inline uint32_t *x32_areg(unsigned n) { return &X.ar[(X.wb * 4 + n) & 63]; }
void x32_exception(uint32_t cause, uint32_t vaddr, uint32_t pc);
void x32_halt(const char *why);
extern int x32_wdt_resets;                         // --wdt: 1 (default) watchdog resets reboot the chip, 0 they are ignored
extern int x32_last_reset;                         // reset reason of the current boot (ROM rtc_get_reset_reason), 1 = power on
void x32_peri_reboot(void);                        // peripherals back to their reset state, RTC and power-on state kept
void x32_set_clock(uint32_t cpu_mhz, uint32_t apb_mhz);
void x32_set_clock_khz(uint32_t cpu_khz, uint32_t apb_khz);   // exact clocks (the library reports Hz; low clocks are not whole MHz)
uint32_t x32_flash_khz(void);                                  // SPI flash clock now: flash_mhz scaled by APB / flash_ref_apb_khz
static inline uint64_t x32_ticks_of(uint64_t cycles)            // ticks for `cycles` CPU cycles, carrying the fraction
{
    uint64_t t = cycles * XE.tpc_fp + XE.tfrac;
    XE.tfrac = (uint32_t)(t & 0xFFFF);
    return t >> 16;
}
void x32_rom_boot_log(void);                         // the ROM bootloader messages of a direct boot from flash 0x1000
void x32_add_cycles(uint64_t n, int cat);        // advance time for work done outside the interpreter

// smp32.c: the two cores. X / XE always hold the *running* core; the other one is parked in a table, and
// switching copies state (nothing else in the emulator needs to know which core runs). Cores take turns in slices
// of XE.smp_quantum cycles, the one that is behind in time goes first, so shared-memory traffic interleaves within
// one quantum of the real order. A core's time is its own XE.cycles / CCOUNT; XE.tick never goes backwards.
enum { X32_PRO = 0, X32_APP = 1 };
void x32_smp_reset(void);                          // both cores parked in reset, PRO is the running one (call after x32_cpu_reset)
void x32_app_start(uint32_t entry);                // release the APP CPU at `entry` (clock now = PRO's time); no-op if running
void x32_app_stop(void);                           // hold the APP CPU in reset
int  x32_app_running(void);
int  x32_core_cur(void);
uint32_t *x32_core_intpend(int core);              // INTERRUPT bits of a core (the running one or the parked one): interrupt matrix output
uint32_t x32_core_ccount(int core);
void x32_run_smp(uint64_t max_cycles);             // like x32_run for the whole chip: min over running cores' time reaches max_cycles
void x32_appcpu_ctrl_written(void);                // DPORT_APPCPU_CTRL_A (0x3FF0002C RESETTING), _B (CLKGATE_EN), _C (RUNSTALL), _D (boot address) were written
void x32_prof_set_core(int core);                  // weak no-op unless the profiler overrides it
uint64_t x32_core_cycles(int core), x32_core_insns(int core);
const uint64_t *x32_core_cat(int core);           // cycles by cause (X32_C_N entries) of a core
void x32_step_smp(void);                          // one instruction of whichever core is due, like x32_run_smp

// mem32.c: data access. *cost gets the extra cycles of the access (cache refill, peripheral wait).
// A fault raises the exception and longjmps out of the instruction.
uint32_t x32_load(uint32_t a, int size, uint32_t pc, uint32_t *cost);
void     x32_store(uint32_t a, uint32_t v, int size, uint32_t pc, uint32_t *cost);
const uint8_t *x32_fetch_ptr(uint32_t pc, uint32_t *cost);   // NULL: fetch error (exception already raised)
int  x32_flash_map(uint32_t vaddr, uint32_t *flash_off);     // 1 if vaddr is mapped flash
void x32_mem_reset(void);
uint32_t x32_flash_line_cycles(void);                         // CPU cycles of one cache line read from flash
uint8_t *x32_ram_ptr(uint32_t a, uint32_t len);               // host pointer for SRAM/RTC ranges, NULL otherwise
extern volatile int x32_fault;                                // set when an access raised an exception

// cache32.c: per-core flash/PSRAM cache, flash MMU tables, DPORT cache registers (docs/ESP32.md, "Memory and cache")
enum { X32_CA_OK = 0, X32_CA_UNMAPPED, X32_CA_OFF, X32_CA_MASKED };
typedef struct {
    uint64_t i_hits, i_misses, d_hits, d_misses;   // instruction fetches / data accesses (flash and PSRAM)
    uint64_t psram_misses, psram_stores;           // line refills from PSRAM, write-through stores
    uint64_t evictions, writebacks;                // valid lines replaced, dirty PSRAM lines written back
    uint64_t flushes, enables;                     // DPORT flush requests, cache enables
} x32_cache_stats;
extern x32_cache_stats X32S;
#define x32_core (XE.core)                                      // core whose cache/MMU the next access uses (0 PRO, 1 APP): the running core, smp32.c
extern uint8_t *x32_psram; extern uint32_t x32_psram_size;    // PSRAM at 0x3F800000 (0 = none)
int  x32_psram_init(uint32_t size);                           // size in bytes (max 4 MiB); 0 removes the PSRAM
void x32_cache_reset(void);                                   // power-on: PRO cache on, APP off, MMU entries invalid
void x32_cache_flush(void);                                   // invalidate both caches
void x32_cache_flush_core(int core);
void x32_mmu_set(int core, unsigned idx, uint16_t val);
int  x32_cache_reg_read(uint32_t a, uint32_t *v);             // DPORT cache registers and MMU tables; 1 = handled
int  x32_cache_reg_write(uint32_t a, uint32_t v);
int  x32_cache_flash(uint32_t a, int data, uint32_t *off, uint32_t *cost);                 // X32_CA_*; adds hit/refill cycles to *cost
int  x32_cache_psram(uint32_t a, uint32_t size, int write, uint32_t *off, uint32_t *cost);
uint32_t x32_psram_line_cycles(void);
uint64_t x32_cache_hits(void), x32_cache_misses(void);

// periph32.c
uint32_t x32_peri_read(uint32_t a, uint32_t pc);
void     x32_peri_write(uint32_t a, uint32_t v, uint32_t pc);
void     x32_peri_reset(void);
void     x32_peri_rom_boot(void);                             // clocks as the ROM leaves them (XTAL) for a direct boot
void     x32_uart_tx(uint8_t c);                              // ROM output path (waits like the ROM if the FIFO is full)
void     x32_uart_rx_push(const uint8_t *p, size_t n);        // host input for UART0
extern FILE *x32_uart_out, *x32_uart1_out;
void     x32_uart1_inject(const uint8_t *p, size_t n, double at_ms);   // host bytes on UART1 RX (the UHCI0 DMA examples)

// rom32.c: vectors + C implementations of mask ROM functions (windowed ABI)
void x32_rom_install(void);
int  x32_rom_call(uint32_t pc);                               // 1 if pc is a ROM function that ran
const char *x32_rom_name(uint32_t pc);

// boot32.c
int  x32_load_image(const char *path, char *err, size_t errlen);   // flash image / app image / ELF
int  x32_load_symbols(const char *elf_path);
const char *x32_sym_name(uint32_t addr, uint32_t *start);           // function containing addr, NULL if none
uint32_t x32_sym_addr(const char *name);

// prof32.c: cycle profiler
void x32_prof_enable(bool on);
extern bool x32_prof_on;
void x32_prof_insn(uint32_t pc, const uint32_t *cyc_by_cat, uint32_t total);
void x32_prof_call(uint32_t target, uint32_t ret_addr);
void x32_prof_ret(uint32_t to_addr);
void x32_prof_exc(uint32_t vector, uint32_t resume_pc);       // exception entry: pseudo-call
void x32_prof_exc_ret(void);
int  x32_prof_dump_functions(const char *path);
int  x32_prof_dump_lines(const char *path);
int  x32_prof_dump_folded(const char *path);
// The same for one core (0 PRO, 1 APP). x32_prof_core_used(1) is true once the APP core ran with the profiler on.
int  x32_prof_core_used(int core);
int  x32_prof_dump_functions_core(const char *path, int core);
int  x32_prof_dump_lines_core(const char *path, int core);
int  x32_prof_dump_folded_core(const char *path, int core);

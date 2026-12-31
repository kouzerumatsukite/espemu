// ESP8266 chip emulator: shared state.
// One emulated chip per process; all state lives in the global E (and cpu fields inside it).
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <setjmp.h>
#include <stdio.h>
#include "chip_profile.h"

#define DRAM_BASE      0x3FFE8000u
#define DRAM_SIZE      0x00018000u   // 96 KiB, 0x3FFE8000..0x3FFFFFFF
#define IRAM_BASE      0x40100000u
#define IRAM_SIZE      0x00010000u   // 64 KiB window (32 KiB IRAM + cache-as-IRAM area + eboot at 0x4010F000)
#define ROM_BASE       0x40000000u
#define ROM_SIZE       0x00010000u
#define FLASHMAP_BASE  0x40200000u
#define FLASHMAP_SIZE  0x00100000u   // 1 MiB cache window
#define RTCMEM_BASE    0x60001000u
#define RTCMEM_SIZE    0x00001000u
#define DPORT_BASE     0x3FF00000u
#define DPORT_SIZE     0x00040000u   // DPORT + WDEV/MAC register space, plain registers unless modelled
#define PERI_BASE      0x60000000u
#define PERI_SIZE      0x00010000u   // 0x60000000..0x6000FFFF (RTC memory at 0x60001000 is checked first)

// Exception causes
#define EXC_ILLEGAL        0
#define EXC_SYSCALL        1
#define EXC_IFETCH_ERR     2
#define EXC_LOADSTORE_ERR  3
#define EXC_LEVEL1_INT     4
#define EXC_DIV0           6
#define EXC_IFETCH_PROHIB  20
#define EXC_LOAD_PROHIB    28
#define EXC_STORE_PROHIB   29

// PS fields
#define PS_INTLEVEL   0x0000000Fu
#define PS_EXCM       0x00000010u
#define PS_UM         0x00000020u

// Interrupt numbers (lx106 / ESP8266)
#define INUM_WDEV    0
#define INUM_SLC     1
#define INUM_SPI     2
#define INUM_RTC     3
#define INUM_GPIO    4
#define INUM_UART    5
#define INUM_CCOMP   6
#define INUM_SOFT    7
#define INUM_WDT     8
#define INUM_FRC1    9
#define INUM_FRC2    10
#define INUM_NMI     14
#define L1_INT_MASK  0x00003FFFu   // interrupts 0..13 are level 1
#define EDGE_INT_MASK 0x00003F80u  // 7 soft, 8..13 edge: latched in intpend

typedef struct {
    uint32_t a[16];
    uint32_t pc;
    uint32_t sar, ps, vecbase, exccause, excvaddr, depc;
    uint32_t epc[4], eps[4], excsave[4];   // index 1..3
    uint32_t intenable;
    uint32_t intpend;      // latched bits: CCOMPARE (6), soft (7), edge (8..13), NMI (14)
    uint32_t ccompare;
    uint32_t ccount_adj;   // CCOUNT = (uint32_t)cycles + ccount_adj
    uint32_t litbase, scompare1, threadptr, debugcause;
    uint32_t misc[4];
    uint32_t sr_other[256]; // unmodelled special registers read back what was written
    int waiting;           // WAITI in progress
} cpu_t;

enum stop_reason { STOP_NONE = 0, STOP_RET, STOP_RESET, STOP_HALT, STOP_QUIT };

enum boot_stage {
    STAGE_OFF = 0, STAGE_ROM, STAGE_EBOOT, STAGE_APP, STAGE_SDK_MAIN, STAGE_SETUP, STAGE_LOOP, STAGE_HALTED
};

typedef struct {
    uint64_t cycles;        // CPU cycles (1 per instruction)
    uint64_t tick;          // virtual time in 1/160 us units
    uint32_t tpc;           // whole ticks per CPU cycle (tpc_fp >> 16): 1 at 160 MHz, 2 at 80 MHz, 0 above 160 MHz
    uint32_t tpf;           // fractional part of ticks per cycle, 16 bits (tpc_fp & 0xFFFF); 0 at 80/160 MHz
    uint32_t tfa;           // fractional tick accumulator
    uint32_t tpc_fp;        // ticks per cycle, 16.16 fixed point: 160000 * 65536 / cpu_khz
    uint32_t cpu_mhz;
    uint32_t cpu_khz;       // CPU clock (52000 reset .. 346667): see components/clock.c
    uint32_t apb_khz;       // APB clock: UART, FRC timers, SPI, sigma-delta, flash SPI (/4) count in these
    uint64_t next_event;    // tick of the next timer/peripheral event
    uint64_t slice_end;     // tick when control returns to the host loop for I/O
    uint64_t ccomp_tick;    // tick when CCOUNT reaches CCOMPARE0
    uint32_t cur_pc;        // PC of the instruction being executed (fault reporting)
    uint32_t irq_lines;     // level-triggered lines from peripherals
    uint32_t irq_req;       // (intpend | irq_lines) & intenable, plus NMI bit
    volatile int stop;      // stop request (enum stop_reason) checked by the run loop
    int call_depth;         // nesting of HLE -> guest calls
    jmp_buf *fault_jmp;     // innermost run loop (guest memory faults abort the instruction)
    jmp_buf reset_jmp;      // top level (reset / power cycle unwinds everything)

    uint8_t *flash; uint32_t flash_size;
    const struct chip_profile *chip_profile;
    uint32_t flash_map_off;          // flash offset mapped at 0x40200000
    uint32_t flash_id;
    int flash_mhz;                   // --flash-mhz: override the image header's flash clock (20, 26, 40 or 80); 0 = use the header
    int16_t dram_fill;               // DRAM/IRAM contents after reset: 0..255 = that byte, -1 = seeded pseudo-random garbage (default; real RAM is not zeroed)
    uint64_t ram_seed;               // PRNG state for dram_fill == -1, advanced on every reset
    unsigned flash_latency;          // 0: instant flash; 1: measured ROM-call timing (default)
    double erase_dither;             // deterministic fast/slow erase selector state
    bool flash_qe_strict;            // --flash-qe strict: quad reads/programs fail unless the flash QE bit is set
    bool flash_dirty;
    // Host-controlled, one-shot NOR fault injection (not guest RAM).
    uint32_t flash_cut_remaining, flash_cut_bytes;
    uint32_t flash_cut_addr, flash_cut_size, flash_cut_done;
    bool flash_cut_fired, flash_cut_erase;

    int stage;
    int reset_reason;       // ROM rtc_get_reset_reason(): 1 power-on, 2 external, 4 watchdog, ... (see rom.c)
    uint64_t boot_count;
    uint64_t sleep_wake_tick; // deep sleep request (RTC 0x60000708 bit 20): E.tick of the RTC timer wake, UINT64_MAX = until reset
    int rtc_unwired;        // 1: GPIO16 is not wired to RST, so the RTC timer cannot wake the chip from deep sleep
    uint64_t boot_cycles;   // E.cycles when the current boot started
    uint64_t tick_epoch;    // E.tick at the last hardware reset (guest-visible time origin)
    uint64_t tick_first;    // E.tick at process start (always 0)
    uint32_t loop_task, loop_dispatches;
    uint32_t sym_setup, sym_loop;    // optional, from the ELF
    int watch_any;                   // --watch list non-empty: check the watch bitmap on every instruction
    FILE *frtrace;                   // --flash-read-trace: one line per data load from the flash window
    uint8_t *fbr;                    // --force-branches active (non-NULL)
    uint32_t *xfrom;                 // --exec-trace: pc executed just before each address's first execution
    uint8_t *frptr;                  // trace: bitmap (1 bit per byte) of flash offsets that were loaded as 32-bit window pointers
    uint8_t *xtrace;                 // --exec-trace: bitmap of executed instruction starts in the flash window
    uint8_t *itrace;                 // --indirect-trace: bitmap (1 bit per halfword) of CALLX0/JX targets in the flash window
    int ctrace;                      // --calltrace window set
    uint64_t ctrace_from, ctrace_to; // emulated us since start
    bool iomux_conf_set;             // --iomux-conf V given
    uint32_t iomux_conf_reset;       // --iomux-conf V: IO_MUX_CONF (0x60000800) value after the ROM; default 0x205 as read on a real board (bit 9 set: HSPI at /1 until firmware clears it)
    bool lax_uart_rx;                // --lax-uart-rx: host serial input reaches UART0 even when GPIO3 is not on U0RXD (default: dropped)
    bool lax_gpio16;                 // --lax-gpio16: GPIO16 output reaches the pin without the GPIO pad function (default: reads 0, measured)
    uint8_t hspi_clock_lost;         // --hspi-clock-lost: 0 rom (default), 1 ctrl, 2 off; see hspi.c (inferred)
    bool lax_gpio_in;                // --lax-gpio-in: GPIO_IN shows pins that are not on their GPIO function too (default: they read 0, measured)
    bool lax_flash_hold;             // --lax-flash-hold: the flash ignores its HOLD input (GPIO9) even with QE clear
    bool lax_hspi;                   // --lax-hspi: no HSPI quirks (ROM-left HSPI registers, first CLOCK write lost, TFT speed limit)
    bool lax_flash80;                // --lax-flash-80: 80 MHz flash refills read right without IO_MUX_CONF bit 8 (default: wrong words like the measured board)
    bool lax_non32;                  // --lax-non32: allow 8/16-bit access to IRAM / flash cache (default: raise EXCCAUSE 3 like real silicon)
    uint32_t mtrace_lo, mtrace_hi;   // --mmiotrace address range (0 = off)
    uint64_t setup_calls, loop_calls;   // this boot
    uint64_t setup_total, loop_total;   // all boots
    bool trace;
    bool strict;            // stop on unimplemented ROM entry instead of returning 0
    volatile int wasm_yield;
    bool (*entry_hook)(uint32_t pc); // optional, checked before each guest instruction
    bool (*dbg_hook)(uint32_t pc);   // optional debugger breakpoint/step hook (0 overhead when NULL)
    void (*guest_service)(void);    // deferred work at the normal SDK scheduler boundary
} emu_t;

extern emu_t E;
// Separate objects (not members of E) so the compiler can tell guest-memory byte stores never alias CPU registers.
extern cpu_t C;
extern uint8_t mem_dram[DRAM_SIZE + 8], mem_iram[IRAM_SIZE + 8], mem_rom[ROM_SIZE + 8], mem_rtc[RTCMEM_SIZE + 8];
void cpu_fetch_invalidate(void);

// Flash instruction cache (soc.c). Hardware reference: pvvx/esp8266web info/libs/bios/SpiFlash.c (ROM Cache_Read_Enable
// at 0x40004678). DPORT 0x3FF0000C bit 8 = cache read enable (bit 0 = flush); DPORT 0x3FF00024 bit 3 hands the IRAM
// block 0x4010C000..0x4010FFFF to the cache, bit 4 also 0x40108000..0x4010BFFF (Cache_Read_Enable third arg: 0 = 16 KiB,
// 1 = 32 KiB). The cache keeps its lines in those IRAM blocks, so this model does too: a 16 KiB block is one way of
// 512 lines x 32 bytes (line size and associativity are not documented; these are the model's assumptions), a hit
// costs nothing, and a miss stalls the CPU for one SPI line read at the flash mode/speed from the image header.
#define ICACHE_LINE      32u
#define ICACHE_SETS      512u
#define ICACHE_WAY0_OFF  0xC000u   // mem_iram offset of way 0 (0x4010C000)
#define ICACHE_WAY1_OFF  0x8000u   // mem_iram offset of way 1 (0x40108000), 32 KiB mode only
typedef struct {
    uint8_t model;            // 1 = emulate the cache (default); 0 = --icache off: flash always mapped, no stalls
    uint8_t enabled;          // READ_EN: flash at 0x40200000 is readable
    uint8_t ways;             // 1 (16 KiB) or 2 (32 KiB)
    uint8_t fault;            // set by a refused access (cache disabled), for the caller's exception cause
    uint32_t last_line;       // fast path: flash line (vaddr >> 5) of the last fetch, ~0 = none
    const uint8_t *last_ptr;  // its data in mem_iram
    uint32_t tag[2][ICACHE_SETS];   // (vaddr >> 5) | 0x80000000 when valid
    uint8_t victim[ICACHE_SETS];    // way to refill next (LRU of two)
    uint32_t miss_ticks;      // stall per miss, 160 MHz ticks
    uint8_t  spi_emu;         // 1 = refill via SPI0 flash_chip_xfer() (+ GPIO6..11 waveforms when exported)
    uint64_t hits, misses, data_misses, stall_ticks, refused;
    uint64_t spi_xfers, data_spi_xfers, spi_bytes;
} icache_t;
extern icache_t IC;
const uint8_t *icache_fetch(uint32_t pc);   // NULL: not readable (IC.fault says whether the cache was off)
void icache_flush(void);
void icache_sync(void);                     // re-read DPORT cache registers

// cpu.c
void cpu_reset(void);
int  cpu_run(uint32_t stop_pc);
void cpu_exception(uint32_t cause, uint32_t vaddr, uint32_t fault_pc);
void irq_update(void);
void irq_raise_edge(int n);
uint32_t cpu_ccount(void);
void cpu_set_freq(uint32_t mhz);
void soc_clock_changed(void);                              // after cpu_set_clocks: peripherals re-base
void cpu_set_clocks(uint32_t cpu_khz, uint32_t apb_khz);   // arbitrary CPU/APB clocks (components/clock.c)
// Time conversions for the 160 MHz tick timebase. APB clock counts -> ticks and back, CPU cycles -> ticks and back (all exact integer maths).
static inline uint64_t apb_to_ticks(uint64_t clks) { return (clks * 160000ull + E.apb_khz / 2) / E.apb_khz; }
static inline uint64_t ticks_to_apb(uint64_t ticks) { return ticks * E.apb_khz / 160000ull; }
static inline uint64_t cyc_to_ticks(uint64_t c) { return (c * E.tpc_fp) >> 16; }
static inline uint64_t cyc_to_ticks_ceil(uint64_t c) { return (c * E.tpc_fp + 0xFFFF) >> 16; }
static inline uint64_t ticks_to_cyc(uint64_t t) { return (t << 16) / E.tpc_fp; }
static inline uint64_t ticks_to_cyc_ceil(uint64_t t) { return ((t << 16) + E.tpc_fp - 1) / E.tpc_fp; }
void cpu_reschedule_ccompare(void);

// soc.c (memory map + peripherals)
uint32_t mem_ld32(uint32_t a);
uint32_t mem_ld16(uint32_t a);
uint32_t mem_ld8(uint32_t a);
void mem_st32(uint32_t a, uint32_t v);
void mem_st16(uint32_t a, uint32_t v);
void mem_st8(uint32_t a, uint32_t v);
const uint8_t *fetch_ptr(uint32_t pc);
// non-faulting accessors for HLE code
uint32_t hle_rd32(uint32_t a);
uint8_t  hle_rd8(uint32_t a);
void hle_wr32(uint32_t a, uint32_t v);
void hle_wr8(uint32_t a, uint8_t v);
void hle_read(uint32_t a, void *dst, uint32_t n);
void hle_write(uint32_t a, const void *src, uint32_t n);
uint8_t *guest_ptr(uint32_t a, uint32_t n);  // contiguous RAM pointer or NULL

void soc_power_on(void);
void soc_reset(bool keep_rtc);
void soc_events(void);
void soc_schedule(void);
uint64_t now_us(void);
void soc_set_input(int pin, int level);   // external drive: 0/1, -1 = released (pull-up)
int  soc_get_input(int pin);
void soc_pin_state(int pin, int *level, char *mode);   // mode: o out, p/z in, u other function, s sigma-delta out
int  soc_sd_duty(int pin);                  // sigma-delta duty % on a GPIO0-15 pin, -1 if not sigma-delta driven
int  soc_sd_bit_at(uint64_t tick);          // exact modulator output bit at an emulated tick
void soc_uart_rx(int u, const uint8_t *d, int n);
#define UART_F_PARITY 1   // sender's parity bit is wrong
#define UART_F_FRAME  2   // stop bit low
#define UART_F_BREAK  4   // line held low for longer than a frame (data 0, frame error)
void soc_uart_rx_flags(int u, const uint8_t *d, int n, int flags);
void soc_uart_break(int u);
void soc_uart_host_line(int u, uint32_t baud, int inverted);   // external sender: baud 0 = same as the UART
void soc_uart_set_cts(int u, int level);   // external CTS/DSR pin level, 1 = deasserted
void soc_uart_set_dsr(int u, int level);
int  soc_uart_rts(int u);                  // RTS/DTR pin level, 0 = asserted
int  soc_uart_dtr(int u);
void soc_flash_command(uint32_t cmd);
void soc_hspi_command(uint32_t cmd);
// Optional device on the HSPI bus (MISO side). Called once per SPI clock beat: `out` holds the `width` (1, 2 or 4)
// bits the master drives (MSB = first/GPIO12 side), the return value the `width` bits it reads back. phase is one of
// HSPI_PH_*. With no slave registered MISO reads as GPIO12 (high unless driven with soc_set_input).
enum { HSPI_PH_CMD = 0, HSPI_PH_ADDR = 1, HSPI_PH_DATA = 2, HSPI_PH_READ = 3 };
typedef uint32_t (*soc_hspi_slave_fn)(void *ctx, int phase, uint32_t out, int width);
void soc_hspi_set_slave(soc_hspi_slave_fn fn, void *ctx);
#include "components/tft_spi.h"
#include "components/i2s_slc.h"

enum { ST_BUS_HSPI = 0, ST_BUS_BITBANG = 1 };
enum { SSD_BUS_I2C = 0, SSD_BUS_HSPI = 1, SSD_BUS_BITBANG_SPI = 2 };
enum { SSD_COLOR_YELLOW_BLUE = 0, SSD_COLOR_WHITE = 1, SSD_COLOR_BLUE = 2, SSD_COLOR_YELLOW = 3 };

typedef struct {
    bool enabled;
    int  bus_mode;      // ST_BUS_HSPI or ST_BUS_BITBANG
    int  dc_pin;        // default 5
    int  cs_pin;        // default 4 (-1 = always active)
    int  mosi_pin;      // default 13 (bit-banged SPI)
    int  sck_pin;       // default 14 (bit-banged SPI)
    int  w, h;          // default 128x128 (up to TFT_MAX_W x TFT_MAX_H)
    int  rotation;      // 0=0, 1=90, 2=180, 3=270 deg CW
    int  controller;    // TFT_CTRL_ST7735, TFT_CTRL_ST7789, TFT_CTRL_ILI9341
    int  x_off, y_off;  // panel RAM column/row offsets (follow: 0..128 from the counter origin; fixed: frame-memory position)
    bool panel_bgr;     // panel native BGR color order
    bool panel_inv;     // panel native IPS inversion (ST7789 IPS: INVON 0x21 = normal)
    bool window_fixed;  // true: x_off/y_off place the glass in frame memory (hardware); false: legacy follow window
    int  gram_w, gram_h;// frame-memory size override (0 = controller native, e.g. ST7789 240x320)
    int  flip;          // TFT_FLIP_*: glass glued mirrored (applied before rotation)
    int  bl_pin;        // backlight GPIO (-1 = none, always lit)
    bool bl_active_low; // backlight lit when the pin is low
    bool gram_random;   // power-on frame memory is per-unit noise (true) or black (false)
    uint32_t gram_seed; // which unit: same seed = same power-on pattern on every power-up
} st7735_cfg_t;

typedef struct {
    bool    enabled;
    int     bus_mode;   // SSD_BUS_I2C, SSD_BUS_HSPI, SSD_BUS_BITBANG_SPI
    int     sda_pin;    // I2C SDA (default 2)
    int     scl_pin;    // I2C SCL (default 12)
    uint8_t addr;       // I2C 7-bit address (default 0x3C)
    int     mosi_pin;   // SPI MOSI (default 13)
    int     sck_pin;    // SPI SCK  (default 14)
    int     dc_pin;     // SPI D/C  (default 5)
    int     cs_pin;     // SPI CS   (default 15, -1 = always active)
    int     w, h;       // 128x64, 128x32, 64x48, 64x32, 72x40
    int     color_mode; // SSD_COLOR_*
    int     rotation;   // 0=0, 1=90, 2=180, 3=270 deg CW
    int     controller; // SSD_CTRL_SSD1306, SSD_CTRL_SH1106, SSD_CTRL_SSD1309
} ssd1306_cfg_t;

enum {
    SSD_CTRL_SSD1306 = 0,
    SSD_CTRL_SH1106  = 1,
    SSD_CTRL_SSD1309 = 2,
};

void soc_st7735_config(int dc_pin, int cs_pin, int w, int h);
void soc_st7735_config_ex(const st7735_cfg_t *cfg);
void soc_st7735_get_config(st7735_cfg_t *out);
void soc_st7735_clear(void);
bool soc_st7735_is_enabled(void);
bool soc_st7735_save_ppm(const char *path);
bool soc_st7735_save_png(const char *path);
void soc_hspi_stats(uint64_t *tx_bytes, uint64_t *pixels);
void soc_ssd1306_config(bool enabled, int sda_pin, int scl_pin, uint8_t addr, int w, int h);
void soc_ssd1306_config_ex(const ssd1306_cfg_t *cfg);
void soc_ssd1306_get_config(ssd1306_cfg_t *out);
void soc_ssd1306_clear(void);
bool soc_ssd1306_save_ppm(const char *path);
bool soc_ssd1306_save_png(const char *path);
bool soc_save_argb_as_png(const char *path, const uint32_t *argb, int w, int h);   // components/png_writer.c
void soc_ssd1306_stats(uint64_t *i2c_bytes, uint64_t *data_bytes);
bool soc_ssd1306_is_enabled(void);
void soc_st7735_render_argb(uint32_t *dst, int *out_w, int *out_h);
void soc_ssd1306_render_argb(uint32_t *dst, int *out_w, int *out_h);

// Optional SDL2 interactive display window (built with -DHAVE_SDL2)
enum { GUI_MODE_AUTO = 0, GUI_MODE_TFT = 1, GUI_MODE_OLED = 2, GUI_MODE_DUAL = 3 };
enum {
    GUI_ACT_NONE = 0,
    GUI_ACT_QUIT = 1,
    GUI_ACT_RESET = 2,
    GUI_ACT_HARD_RESET = 3,
    GUI_ACT_SNAPSHOT = 4,
    GUI_ACT_REBOOT_FIRMWARE = 5,
    GUI_ACT_CLOSE_FIRMWARE = 6,
    GUI_ACT_SNAPSHOT_PNG = 7
};
#ifdef HAVE_SDL2
bool gui_init(int mode, int scale, int fps, const char *title);
int  gui_poll_and_render(uint64_t wall_now_ns);
void gui_shutdown(void);
#endif

// Runtime firmware & emulation controls (host / main.c)
bool        emu_is_loaded(void);
const char *emu_get_firmware_name(void);
bool        emu_load_firmware(const char *path, uint32_t offset, bool keep_existing, char *err, size_t err_cap);
void        emu_close_firmware(void);
bool        emu_save_flash_to(const char *path, char *err, size_t err_cap);
double      emu_get_speed(void);
void        emu_set_speed(double s);
uint32_t    emu_get_insns_per_frame(void);
void        emu_set_insns_per_frame(uint32_t n);
bool        emu_is_paused(void);
void        emu_set_paused(bool p);
uint32_t    emu_get_cpu_mhz(void);
void        emu_set_cpu_mhz(uint32_t mhz);
void        emu_get_stats(uint64_t *cycles_out, uint64_t *virt_us_out, int *stage_out);
int         emu_console_count(void);
const char *emu_console_line(int idx);
void        emu_console_clear(void);
uint32_t spi_flash_read(uint32_t addr, void *dst, uint32_t n);
uint32_t spi_flash_write(uint32_t addr, const void *src, uint32_t n);
uint32_t spi_flash_erase(uint32_t addr, uint32_t n);
uint32_t spi_flash_write_page(uint32_t addr, const void *src, uint32_t n);
uint64_t flash_rom_write_ns(const uint8_t *buf, uint32_t n);   // busy time of a program of n bytes (ns; 0 when latency is off)
uint64_t flash_erase_ns(uint32_t sector);                       // busy time of a 4 KB sector erase, from the flash contents
uint64_t flash_block_erase_ns(uint32_t first_sector, uint32_t size);   // 32/64 KB block erase 
uint64_t flash_direct_program_ns(const uint8_t *buf, uint32_t n);   // busy time of a direct SPI0 page program
uint64_t flash_chip_erase_ns(void);                              // whole-chip erase 
uint32_t flash_programmed_pages(void);      // 256 B pages holding any non-0xFF byte (erase-time model input)
void flash_pages_invalidate(void);          // call after rewriting E.flash directly
void spi_flash_cut_check(void);  // unwind at a safe boundary, after temporary host buffers are freed
bool soc_flash_qe(void);                    // flash status register 2 QE bit
void soc_flash_set_qe(bool on);
uint32_t soc_flash_status(void);            // SR1 | WEL<<1 | SR2<<8
void uart_tx_byte(int u, uint8_t b);

// rom.c
void rom_init(void);
void rom_boot(void);           // ROM loader: banner, load image at flash 0x0, jump
void watch_hit(uint32_t pc);
void ctrace_log(uint32_t from, uint32_t to);
void itrace_log(uint32_t target);
void mtrace_log(int write, uint32_t addr, uint32_t val);
int watch_test(uint32_t pc);
void watch_add(uint32_t pc, const char *name);
void rom_hle(uint32_t pc);     // PC is inside the ROM region
uint32_t guest_call(uint32_t fn, int nargs, const uint32_t *args);
void rom_wake_scheduler(void);
const char *rom_name(uint32_t pc);

// host.c (main)
void host_service(void);       // called at slice ends: I/O, pacing
void ev_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void ev_stage(int stage);
void ev_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void emu_halt(const char *fmt, ...) __attribute__((format(printf, 1, 2), noreturn));

void emu_watchdog_reset(void) __attribute__((noreturn));

// setjmp codes on E.reset_jmp (main.c's reset/boot dispatcher)
enum { RJ_POWER = 1, RJ_EXT = 2, RJ_SOFT = 3, RJ_WDT = 4, RJ_DEEPSLEEP = 5, RJ_HALT = 9, RJ_QUIT = 10, RJ_IDLE = 11, RJ_FLASH_CUT = 12 };

// RTC block (soc.c)
uint32_t soc_rtc_count(void);                 // RTC_COUNTER at 0x6000071C
uint64_t soc_rtc_ticks(uint32_t rtc_ticks);   // E.tick span of that many RTC clock ticks

// Debugger & Xtensa LX106 disassembler API
#define EMU_MAX_BPS 16
void     emu_dbg_step(uint32_t count);
bool     emu_dbg_bp_add(uint32_t addr);
bool     emu_dbg_bp_remove(uint32_t addr);
bool     emu_dbg_bp_toggle(uint32_t addr);
bool     emu_dbg_bp_has(uint32_t addr);
void     emu_dbg_bp_clear(void);
int      emu_dbg_bp_list(uint32_t *out, int cap);
uint32_t emu_dbg_last_hit(void);
int      emu_disasm_at(uint32_t pc, char *out, size_t cap);
void     emu_dbg_dump_regs(void);

// Live memory inspector & pixel-canvas access heatmap watcher
#define DBG_MEM_MAX_SIZE 16384u
typedef struct {
    bool     active;
    uint32_t base;
    uint32_t size;
    uint32_t r_cnt[DBG_MEM_MAX_SIZE];
    uint32_t w_cnt[DBG_MEM_MAX_SIZE];
} dbg_mem_watch_t;
extern dbg_mem_watch_t g_mem_watch;

bool emu_peek_byte(uint32_t addr, uint8_t *out);
bool emu_peek_u32(uint32_t addr, uint32_t *out);
bool emu_poke_byte(uint32_t addr, uint8_t val);

// CPU Hotspot Profiler & Symbol Map (.map / .elf) API
#define PROF_SLOTS 32768u
typedef struct {
    bool     active;
    uint64_t total_hits;
    uint32_t pc[PROF_SLOTS];
    uint64_t hits[PROF_SLOTS];
} dbg_prof_t;
#include "components/prof_core.h"
// One hotspot table per core; `g_prof` is the table of the core that is running (core 0 on an ESP8266).
extern dbg_prof_t g_prof_c[PROF_CORES];
#define g_prof (g_prof_c[g_prof_core])

typedef struct {
    uint32_t addr;
    uint64_t hits;
    char     name[48];
} prof_entry_t;

#include "components/icache_prof.h"
#include "components/line_prof.h"
#include "components/wasm_jit_bridge.h"

void emu_prof_set_active(bool on);
bool emu_prof_is_active(void);
void emu_prof_reset(void);
int  emu_prof_top(prof_entry_t *out, int max_out, uint64_t *total_out);
int  emu_prof_top_core(int core, prof_entry_t *out, int max_out, uint64_t *total_out);

int         emu_sym_load_map(const char *path, char *err, size_t err_cap);
void        emu_sym_clear(void);
int         emu_sym_count(void);
const char *emu_sym_lookup(uint32_t addr, uint32_t *sym_addr_out);

// Virtual Buzzer Module (Active + Passive, up to 4 concurrent)
#define MAX_BUZZERS 4
enum buzzer_type { BUZZ_ACTIVE = 0, BUZZ_PASSIVE = 1 };

typedef struct {
    bool enabled;
    int  type;         // BUZZ_ACTIVE or BUZZ_PASSIVE
    int  pin;          // 0..16
    bool active_high;  // for BUZZ_ACTIVE: true = HIGH sounds, false = LOW sounds
    int  active_freq;  // for BUZZ_ACTIVE: Hz (default 2300 Hz)
} buzzer_cfg_t;

void soc_buzzer_get_config(int idx, buzzer_cfg_t *out);
void soc_buzzer_set_config(int idx, const buzzer_cfg_t *cfg);
bool soc_buzzer_any_sounding(void);
int  soc_buzzer_current_hz(int idx);
void soc_buzzer_mix_audio(int16_t *dst, int samples, int sample_rate);

// 8-Channel Logic Analyzer Module (80 MHz / 2^n capture, trigger align, VCD/CSV/RAW export)
#define LA_CHANNELS   8
#define LA_RING_SIZE  16384
typedef struct {
    uint64_t tick;       // E.tick (1/160 us resolution)
    uint32_t gpio_mask;  // bits 0..16 = live pin levels
} la_sample_t;
enum { LA_TRIG_FREE = 0, LA_TRIG_RISE = 1, LA_TRIG_FALL = 2, LA_TRIG_ANY = 3 };

void     soc_la_set_enabled(bool en);
bool     soc_la_is_enabled(void);
void     soc_la_set_div(uint32_t div);  // 80 MHz / div (1, 2, 4, 8, ..., 8192)
uint32_t soc_la_get_div(void);
void     soc_la_set_cap(int max_edges, uint64_t max_dur_us); // 0 = default/unlimited
void     soc_la_get_cap(int *max_edges, uint64_t *max_dur_us);
void     soc_la_set_trigger(int mode, int pin);
void     soc_la_get_trigger(int *mode, int *pin, bool *triggered, bool *armed, uint64_t *trig_tick_out);
void     soc_la_arm(void);
void     soc_la_clear(void);
int      soc_la_snapshot(la_sample_t *out, int max_n, uint64_t *now_tick_out);
uint32_t soc_la_live_mask(void);
bool     soc_la_save_vcd(const char *path, const int ch_pins[LA_CHANNELS], const char *const ch_names[LA_CHANNELS]);
bool     soc_la_save_csv(const char *path, const int ch_pins[LA_CHANNELS], const char *const ch_names[LA_CHANNELS], bool with_timestamp);
bool     soc_la_save_raw(const char *path, const int ch_pins[LA_CHANNELS]);

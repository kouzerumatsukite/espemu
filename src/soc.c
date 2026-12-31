// ESP8266 memory map and peripheral register models.
#include "soc_internal.h"
#include "storage_trace.h"
#include "components/spi_flash_chip.h"
#include "components/uart.h"
#include "components/gpio.h"
#include "components/rtc.h"
#include "components/timers.h"
#include "components/clock.h"
#include "components/watchdog.h"
#include "components/spi0_flash.h"
#include "components/hspi.h"
#include "components/dport_mac.h"
#include "components/icache.h"
#include "components/i2s_slc.h"
#include "components/usb_ls.h"
#include <stdio.h>
#include <math.h>
#include <stdlib.h>

uint32_t peri[PERI_SIZE / 4];      // 0x60000000..0x60000FFF backing store
uint32_t dport[DPORT_SIZE / 4];    // 0x3FF00000..0x3FF3FFFF backing store
uint32_t rng_state = 0x9E3779B9u;

uint64_t now_us(void) { return (E.tick - E.tick_epoch) / 160; }

#ifndef __EMSCRIPTEN__
// Native, opt-in flash trace. Classifies accesses by physical starting address.
enum { ST_N=4096, ST_K=9 };
typedef struct {uint64_t calls,bytes,ticks,words,dm,im;} storage_bin;
typedef struct {char name[32];uint32_t lo,hi;} storage_region;
static storage_region storage_regions[ST_K]={{"other",0,0}};
static unsigned storage_count=1,storage_max,storage_ready;
static storage_bin *storage_bins;
static uint64_t storage_bin_us=100000,storage_dropped;
static FILE *storage_uart_file;
static const char *storage_path;
static void storage_dump(void){
    if(storage_path){
        FILE *f=fopen(storage_path,"w");
        if(!f)perror(storage_path);
        else {
            fprintf(f,"bin_start_us,region,rom_calls,rom_bytes,rom_ticks,mapped_words,data_refills,instruction_refills\n");
            for(unsigned i=0;i<=storage_max;++i)for(unsigned k=0;k<storage_count;++k){
                storage_bin *b=&storage_bins[i*storage_count+k];
                fprintf(f,"%llu,%s,%llu,%llu,%llu,%llu,%llu,%llu\n",
                    (unsigned long long)(i*storage_bin_us),storage_regions[k].name,
                    (unsigned long long)b->calls,(unsigned long long)b->bytes,(unsigned long long)b->ticks,
                    (unsigned long long)b->words,(unsigned long long)b->dm,(unsigned long long)b->im);
            }
            fprintf(f,"# dropped_events=%llu\n",(unsigned long long)storage_dropped);
            fclose(f);
        }
    }
    if(storage_uart_file)fclose(storage_uart_file);
    free(storage_bins);
}
static void storage_bad(void){
    fprintf(stderr,"invalid STORAGE_REGIONS (name:hex-start:hex-end, up to eight disjoint ranges) or STORAGE_BIN_US (positive integer)\n");exit(2);
}
static void storage_init(void){
    if(storage_ready)return;
    storage_ready=1;storage_path=getenv("STORAGE_PROFILE");
    const char *uart=getenv("STORAGE_UART");
    if(!storage_path&&!uart)return;
    const char *regions=getenv("STORAGE_REGIONS"),*bin=getenv("STORAGE_BIN_US");
    if(bin){char *tail;unsigned long long n=strtoull(bin,&tail,10);if(!n||*tail||n>UINT64_MAX/160/ST_N)storage_bad();storage_bin_us=n;}
    if(regions){
        while(*regions){
            char name[32];unsigned lo,hi;int used=0;
            if(storage_count==ST_K||sscanf(regions,"%31[A-Za-z0-9_-]:%x:%x%n",name,&lo,&hi,&used)!=3||
                lo>=hi||(regions[used]&&regions[used]!=','))storage_bad();
            for(unsigned k=1;k<storage_count;++k)if(!strcmp(storage_regions[k].name,name)||
                (lo<storage_regions[k].hi&&hi>storage_regions[k].lo))storage_bad();
            if(!strcmp(name,"other"))storage_bad();
            storage_region *r=&storage_regions[storage_count++];strcpy(r->name,name);r->lo=lo;r->hi=hi;
            regions+=used;if(*regions==','){++regions;if(!*regions)storage_bad();}
        }
    }
    if(storage_path){storage_bins=calloc(ST_N*storage_count,sizeof(*storage_bins));if(!storage_bins){fprintf(stderr,"cannot allocate storage counters\n");exit(2);}}
    if(uart){storage_uart_file=fopen(uart,"w");if(!storage_uart_file){perror(uart);exit(2);}}
    atexit(storage_dump);
}
static inline storage_bin *storage_at(uint32_t addr,uint64_t tick){
    if(!storage_ready)storage_init();
    if(!storage_bins)return NULL;
    uint64_t i=(tick-E.tick_first)/(160*storage_bin_us);
    if(i>=ST_N){++storage_dropped;return NULL;}
    if(i>storage_max)storage_max=(unsigned)i;
    unsigned k;
    for(k=1;k<storage_count;++k)if(addr>=storage_regions[k].lo&&addr<storage_regions[k].hi)break;
    if(k==storage_count)k=0;
    return &storage_bins[i*storage_count+k];
}
void storage_rom(uint32_t at,uint32_t n,uint64_t start,uint64_t dt){
    storage_bin *b=storage_at(at,start);if(b){++b->calls;b->bytes+=n;b->ticks+=dt;}
}
void storage_mapped(uint32_t at){
    storage_bin *b=storage_at(at,E.tick);if(b)++b->words;
}
void storage_refill(uint32_t at,int data){
    storage_bin *b=storage_at(at,E.tick);if(b){if(data)++b->dm;else ++b->im;}
}
void storage_uart(int u,uint8_t b){
    if(!storage_ready)storage_init();
    if(u||!storage_uart_file)return;
    static char line[1024];static unsigned len;
    if(b=='\n'||len==sizeof line-1){
        line[len]=0;fprintf(storage_uart_file,"%llu\t%s\n",(unsigned long long)((E.tick-E.tick_first)/160),line);len=0;
    }
    if(b!='\r'&&b!='\n')line[len++]=b;
}
#endif

// ---------------------------------------------------------------- fault helpers
static void __attribute__((noreturn)) fault(uint32_t cause, uint32_t addr)
{
    cpu_exception(cause, addr, C.pc);
    if (E.fault_jmp) longjmp(*E.fault_jmp, 1);
    emu_halt("guest fault outside the run loop: cause %u addr %08x", cause, addr);
}


// ---------------------------------------------------------------- peripheral dispatch
static uint32_t peri_read(uint32_t off)
{
    uint32_t io;
    if (i2s_slc_read(off, &io)) return io;
    if (off >= WDT_OFF && off <= WDT_END) return wdt_read(off - WDT_OFF);
    if (off < 0x100) return uart_read(0, off);
    if (off >= 0xF00 && off < 0x1000) return uart_read(1, off - 0xF00);
    if (off >= 0x300 && off < 0x400) return gpio_read(off - 0x300);
    if (off >= 0x600 && off < 0x700) return timer_read(off - 0x600);
    if (off == 0x100) return hspi_read_cmd(peri[off / 4]);     // SPI1 CMD
    if (gpio16_read(off, &io)) return io;
    if (rtc_read(off, &io)) return io;
    return peri[off / 4];
}

static void peri_write(uint32_t off, uint32_t v)
{
    if (i2s_slc_write(off, v)) { soc_schedule(); return; }
    if (off >= WDT_OFF && off <= WDT_END) { wdt_write(off - WDT_OFF, v); return; }
    if (off < 0x100) { uart_write(0, off, v); return; }
    if (off >= 0xF00 && off < 0x1000) { uart_write(1, off - 0xF00, v); return; }
    if (off >= 0x300 && off < 0x400) { gpio_write(off - 0x300, v); return; }
    if (off >= 0x600 && off < 0x700) { timer_write(off - 0x600, v); return; }
    peri[off / 4] = off == 0x118 ? hspi_clock_write(v) : v;   // HSPI CLOCK: the first write after reset is lost (inferred, see hspi.c)
    if (off == 0x100) soc_hspi_command(v);                    // SPI1 (HSPI) CMD
    else if (off == 0x200) soc_flash_command(v);              // SPI0 CMD
    else if (off == 0x208 || off == 0x218) { spi0_clock_written(off); icache_sync(); }   // SPI0 CTRL / CLOCK: the refill time follows the flash clock
    else if (gpio16_write(off, v)) {}
    else if (rtc_write(off, v)) {}
    else iomux_write(off);
}

// ---------------------------------------------------------------- memory map
const uint8_t *fetch_ptr(uint32_t pc)
{
    if (pc - IRAM_BASE < IRAM_SIZE) return mem_iram + (pc - IRAM_BASE);
    if (pc - FLASHMAP_BASE < FLASHMAP_SIZE) {
        uint32_t fo = E.flash_map_off + (pc - FLASHMAP_BASE);
        if (fo + 4 <= E.flash_size) return E.flash + fo;
    }
    return NULL;
}

static uint32_t mmio_ld32(uint32_t a, int *ok)
{
    *ok = 1;
    if (a - DRAM_BASE < DRAM_SIZE) return rd32le(mem_dram + (a - DRAM_BASE));
    if (a - IRAM_BASE < IRAM_SIZE) return rd32le(mem_iram + (a - IRAM_BASE));
    if (a - FLASHMAP_BASE < FLASHMAP_SIZE) {
        uint32_t fv;
        if (IC.model) fv = icache_ld32(a, ok);
        else { uint32_t fo = E.flash_map_off + (a - FLASHMAP_BASE); fv = fo + 4 <= E.flash_size ? rd32le(E.flash + fo) : 0xFFFFFFFFu; }
        if (E.frptr && fv - 0x40210000u < 0xF0000u) { uint32_t po = fv - 0x40200000u; E.frptr[po >> 3] |= (uint8_t)(1u << (po & 7)); }
        if(*ok)storage_mapped(E.flash_map_off+a-FLASHMAP_BASE);
        if (E.frtrace) fprintf(E.frtrace, "%x %x %x\n", C.pc, a - FLASHMAP_BASE, fv);   // pc, flash offset, value
        return fv;
    }
    if (a - ROM_BASE < ROM_SIZE) return rd32le(mem_rom + (a - ROM_BASE));
    if (a - RTCMEM_BASE < RTCMEM_SIZE) return rd32le(mem_rtc + (a - RTCMEM_BASE));
    if (a - PERI_BASE < PERI_SIZE) return peri_read((a - PERI_BASE) & ~3u);
    if (a - DPORT_BASE < DPORT_SIZE) return dport_read((a - DPORT_BASE) & ~3u);
    *ok = 0;
    return 0;
}

static int mmio_st32(uint32_t a, uint32_t v)
{
    if (a - DRAM_BASE < DRAM_SIZE) { memcpy(mem_dram + (a - DRAM_BASE), &v, 4); return 1; }
    if (a - IRAM_BASE < IRAM_SIZE) { memcpy(mem_iram + (a - IRAM_BASE), &v, 4); return 1; }
    if (a - RTCMEM_BASE < RTCMEM_SIZE) { memcpy(mem_rtc + (a - RTCMEM_BASE), &v, 4); return 1; }
    if (a - PERI_BASE < PERI_SIZE) { peri_write((a - PERI_BASE) & ~3u, v); return 1; }
    if (a - DPORT_BASE < DPORT_SIZE) { dport_write((a - DPORT_BASE) & ~3u, v); return 1; }
    return 0;
}

// Real ESP8266: IRAM (0x40100000..) and the flash cache window (0x40200000..) only support 32-bit
// transfers; l8ui/l16ui/l16si/s8i/s16i there raise LoadStoreError (EXCCAUSE 3). On by default; --lax-non32 turns it off.
static inline int non32_region(uint32_t a) { return a - IRAM_BASE < IRAM_SIZE || a - FLASHMAP_BASE < FLASHMAP_SIZE; }
#define NON32_CHECK(a) do { if (!E.lax_non32 && non32_region(a)) fault(EXC_LOADSTORE_ERR, (a)); } while (0)

static int is_mmio(uint32_t a) { return a - PERI_BASE < PERI_SIZE || a - DPORT_BASE < DPORT_SIZE; }

uint32_t mem_ld32(uint32_t a)
{
    int ok; uint32_t v = mmio_ld32(a, &ok);
    if (E.mtrace_hi && a >= E.mtrace_lo && a <= E.mtrace_hi) mtrace_log(0, a, v);
    if (!ok) fault(load_fault_cause(a), a);
    return v;
}

uint32_t mem_ld16(uint32_t a)
{
    int ok; uint32_t v;
    NON32_CHECK(a);
    if (is_mmio(a)) { v = mmio_ld32(a & ~3u, &ok); v >>= (a & 2) * 8; }
    else { uint8_t lo = (uint8_t)mmio_ld32(a, &ok); if (!ok) fault(load_fault_cause(a), a); uint8_t hi = (uint8_t)mmio_ld32(a + 1, &ok); v = lo | (hi << 8); }
    if (!ok) fault(load_fault_cause(a), a);
    return v & 0xFFFF;
}

uint32_t mem_ld8(uint32_t a)
{
    int ok; uint32_t v;
    NON32_CHECK(a);
    if (is_mmio(a)) { v = mmio_ld32(a & ~3u, &ok) >> ((a & 3) * 8); }
    else v = mmio_ld32(a, &ok);
    if (!ok) fault(load_fault_cause(a), a);
    return v & 0xFF;
}

void mem_st32(uint32_t a, uint32_t v)
{
    if (E.mtrace_hi && a >= E.mtrace_lo && a <= E.mtrace_hi) mtrace_log(1, a, v);
    if (!mmio_st32(a, v)) fault(EXC_STORE_PROHIB, a);
}

static void st_sub(uint32_t a, uint32_t v, int bytes)
{
    NON32_CHECK(a);
    if (is_mmio(a)) {
        uint32_t al = a & ~3u, sh = (a & 3) * 8, mask = (bytes == 1 ? 0xFFu : 0xFFFFu) << sh;
        int ok; uint32_t old = mmio_ld32(al, &ok);
        if (al - PERI_BASE < 4 || al - (PERI_BASE + 0xF00) < 4) old = 0;   // UART FIFO: write the byte itself
        mmio_st32(al, (old & ~mask) | ((v << sh) & mask));
        return;
    }
    uint8_t *p = NULL;
    if (a - DRAM_BASE < DRAM_SIZE) p = mem_dram + (a - DRAM_BASE);
    else if (a - IRAM_BASE < IRAM_SIZE) p = mem_iram + (a - IRAM_BASE);
    else if (a - RTCMEM_BASE < RTCMEM_SIZE) p = mem_rtc + (a - RTCMEM_BASE);
    if (!p) fault(EXC_STORE_PROHIB, a);
    p[0] = (uint8_t)v;
    if (bytes == 2) p[1] = (uint8_t)(v >> 8);
}
void mem_st16(uint32_t a, uint32_t v) { st_sub(a, v, 2); }
void mem_st8(uint32_t a, uint32_t v) { st_sub(a, v, 1); }

// Non-faulting accessors for HLE code (bad pointers are logged, reads return 0).
uint8_t *guest_ptr(uint32_t a, uint32_t n)
{
    if (a - DRAM_BASE < DRAM_SIZE && n <= DRAM_SIZE - (a - DRAM_BASE)) return mem_dram + (a - DRAM_BASE);
    if (a - IRAM_BASE < IRAM_SIZE && n <= IRAM_SIZE - (a - IRAM_BASE)) return mem_iram + (a - IRAM_BASE);
    if (a - RTCMEM_BASE < RTCMEM_SIZE && n <= RTCMEM_SIZE - (a - RTCMEM_BASE)) return mem_rtc + (a - RTCMEM_BASE);
    return NULL;
}

uint8_t hle_rd8(uint32_t a)
{
    int ok; uint32_t v;
    if (is_mmio(a)) v = mmio_ld32(a & ~3u, &ok) >> ((a & 3) * 8);
    else v = mmio_ld32(a, &ok);
    if (!ok) { ev_log("HLE read from unmapped %08x (pc %08x)", a, C.pc); return 0; }
    return (uint8_t)v;
}

uint32_t hle_rd32(uint32_t a)
{
    int ok; uint32_t v = mmio_ld32(a, &ok);
    if (!ok) { ev_log("HLE read from unmapped %08x (pc %08x)", a, C.pc); return 0; }
    return v;
}

void hle_wr8(uint32_t a, uint8_t v)
{
    uint8_t *p = guest_ptr(a, 1);
    if (p) { *p = v; return; }
    if (is_mmio(a)) {
        int ok; uint32_t al = a & ~3u, sh = (a & 3) * 8, old = mmio_ld32(al, &ok);
        mmio_st32(al, (old & ~(0xFFu << sh)) | ((uint32_t)v << sh));
        return;
    }
    ev_log("HLE write to unmapped %08x (pc %08x)", a, C.pc);
}

void hle_wr32(uint32_t a, uint32_t v)
{
    if (!mmio_st32(a, v)) ev_log("HLE write to unmapped %08x (pc %08x)", a, C.pc);
}

void hle_read(uint32_t a, void *dst, uint32_t n)
{
    uint8_t *p = guest_ptr(a, n);
    if (p) { memcpy(dst, p, n); return; }
    for (uint32_t i = 0; i < n; i++) ((uint8_t *)dst)[i] = hle_rd8(a + i);
}

void hle_write(uint32_t a, const void *src, uint32_t n)
{
    uint8_t *p = guest_ptr(a, n);
    if (p) { memcpy(p, src, n); return; }
    for (uint32_t i = 0; i < n; i++) hle_wr8(a + i, ((const uint8_t *)src)[i]);
}

// ---------------------------------------------------------------- scheduling
void soc_schedule(void)
{
    uint64_t n = E.slice_end, d;
    if ((d = wdt_due()) < n) n = d;
    if ((d = dport_mac_due()) < n) n = d;
    if ((d = rtc_due_tick()) < n) n = d;
    if ((d = uart_due()) < n) n = d;
    if (E.ccomp_tick < n) n = E.ccomp_tick;
    if ((d = hspi_due()) < n) n = d;
    if ((d = timers_due()) < n) n = d;
    if ((d = i2s_slc_due()) < n) n = d;
    if ((d = soc_usb_ls_due()) < n) n = d;
    E.next_event = n;
}

void soc_events(void)
{
    uint64_t now = E.tick;
    if (now >= wdt_due()) wdt_event();
    dport_mac_event(now);
    for (int u = 0; u < 2; u++) uart_update_if_due(u, now);
    if (now >= i2s_slc_due()) i2s_slc_event(now);
    if (now >= rtc_due_tick()) rtc_event();
    hspi_event(now);
    if (now >= E.ccomp_tick) {
        C.intpend |= 1u << INUM_CCOMP;
        irq_update();
        E.ccomp_tick += cyc_to_ticks(0x100000000ull);
    }
    timers_event(now);
    if (now >= soc_usb_ls_due()) soc_usb_ls_event(now);
    if (now >= E.slice_end) {
        E.slice_end = now + SLICE_TICKS;
        soc_schedule();
        host_service();
    }
    soc_schedule();
}

// The CPU/APB clocks changed: peripherals that count APB clocks keep their count and carry on at the new rate.
void soc_clock_changed(void)
{
    timers_clock_changed();
    icache_sync();                          // the flash refill time is counted in APB clocks
    soc_schedule();
}

// ---------------------------------------------------------------- reset
// Real RAM is not cleared by a reset, so firmware that skips a C runtime and reads an
// unset static sees leftovers. Default to seeded pseudo-random garbage (repeatable per
// run and different at each reset); --ram-fill BYTE restores a constant fill.
static void ram_fill(uint8_t *mem, size_t n)
{
    if (E.dram_fill >= 0) { memset(mem, E.dram_fill, n); return; }
    uint64_t x = E.ram_seed ? E.ram_seed : 0x9E3779B97F4A7C15ull;
    for (size_t i = 0; i < n; i += 8) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;     // xorshift64
        size_t m = n - i < 8 ? n - i : 8;
        memcpy(mem + i, &x, m);
    }
    E.ram_seed = x;
}

void soc_reset(bool keep_rtc)
{
    // The RTC domain (0x60000700..0x600007FF: counter, SLP_VAL, scratch, wake status) survives every reset but a power cycle.
    uint32_t rtc_regs[64];
    memcpy(rtc_regs, &peri[0x700 / 4], sizeof rtc_regs);
    memset(peri, 0, sizeof peri);
    if (keep_rtc) memcpy(&peri[0x700 / 4], rtc_regs, sizeof rtc_regs);
    memset(dport, 0, sizeof dport);
    clock_reset(keep_rtc);                  // DPORT CLK_CTL is back to 0 (CPU x2 off); the PLL registers survive a software reset
    spi0_reset();
    icache_flush();
    icache_sync();                         // cache off: the boot ROM loads images with SPIRead
    i2s_slc_reset();
    wdt_reset();
    dport_mac_reset();
    hspi_reset();
    uart_reset();
    timers_reset();
    if (!keep_rtc) memset(mem_rtc, 0, sizeof mem_rtc);
    ram_fill((uint8_t *)mem_dram, sizeof mem_dram);
    ram_fill((uint8_t *)mem_iram, sizeof mem_iram);
    E.irq_lines = 0;
    rtc_reset(keep_rtc);
    E.flash_map_off = 0;
    cpu_fetch_invalidate();
    gpio_reset();                          // last: its first evaluation sees every other block in its reset state
}

void soc_power_on(void)
{
    for (int i = 0; i <= 16; i++) ext_level[i] = -1;
    soc_reset(false);
    soc_usb_ls_reset();
    soc_st7735_clear();   // the panel powers up with the board: frame memory back to its power-on content
}

// ---- Side-effect-free memory peek & pixel-canvas access watcher ----
dbg_mem_watch_t g_mem_watch;

bool emu_peek_byte(uint32_t a, uint8_t *out)
{
    if (a - DRAM_BASE < DRAM_SIZE) { *out = mem_dram[a - DRAM_BASE]; return true; }
    if (a - IRAM_BASE < IRAM_SIZE) { *out = mem_iram[a - IRAM_BASE]; return true; }
    if (a - FLASHMAP_BASE < FLASHMAP_SIZE) {
        uint32_t fo = E.flash_map_off + (a - FLASHMAP_BASE);
        if (E.flash && fo < E.flash_size) { *out = E.flash[fo]; return true; }
        *out = 0xFF; return true;
    }
    if (a - ROM_BASE < ROM_SIZE) { *out = mem_rom[a - ROM_BASE]; return true; }
    if (a - RTCMEM_BASE < RTCMEM_SIZE) { *out = mem_rtc[a - RTCMEM_BASE]; return true; }
    if (a - PERI_BASE < PERI_SIZE) {
        uint32_t off = a - PERI_BASE;
        uint32_t w = (off / 4 < PERI_SIZE / 4) ? peri[off / 4] : 0;
        *out = (uint8_t)((w >> ((off & 3) * 8)) & 0xFFu);
        return true;
    }
    if (a - DPORT_BASE < DPORT_SIZE) {
        uint32_t off = a - DPORT_BASE;
        uint32_t w = (off / 4 < DPORT_SIZE / 4) ? dport[off / 4] : 0;
        *out = (uint8_t)((w >> ((off & 3) * 8)) & 0xFFu);
        return true;
    }
    *out = 0;
    return false;
}

bool emu_peek_u32(uint32_t a, uint32_t *out)
{
    uint8_t b0, b1, b2, b3;
    if (!emu_peek_byte(a, &b0) || !emu_peek_byte(a + 1, &b1) ||
        !emu_peek_byte(a + 2, &b2) || !emu_peek_byte(a + 3, &b3)) {
        *out = 0;
        return false;
    }
    *out = (uint32_t)b0 | ((uint32_t)b1 << 8) | ((uint32_t)b2 << 16) | ((uint32_t)b3 << 24);
    return true;
}

dbg_prof_t g_prof;

bool emu_poke_byte(uint32_t a, uint8_t v)
{
    if (a - DRAM_BASE < DRAM_SIZE) { mem_dram[a - DRAM_BASE] = v; return true; }
    if (a - IRAM_BASE < IRAM_SIZE) { mem_iram[a - IRAM_BASE] = v; return true; }
    if (a - RTCMEM_BASE < RTCMEM_SIZE) { mem_rtc[a - RTCMEM_BASE] = v; return true; }
    if (a - FLASHMAP_BASE < FLASHMAP_SIZE) {
        uint32_t fo = E.flash_map_off + (a - FLASHMAP_BASE);
        if (E.flash && fo < E.flash_size) { E.flash[fo] = v; E.flash_dirty = true; return true; }
        return false;
    }
    if (a - PERI_BASE < PERI_SIZE) {
        uint32_t off = a - PERI_BASE;
        if (off / 4 < PERI_SIZE / 4) {
            uint32_t sh = (off & 3u) * 8u;
            peri[off / 4] = (peri[off / 4] & ~(0xFFu << sh)) | ((uint32_t)v << sh);
            return true;
        }
        return false;
    }
    if (a - DPORT_BASE < DPORT_SIZE) {
        uint32_t off = a - DPORT_BASE;
        if (off / 4 < DPORT_SIZE / 4) {
            uint32_t sh = (off & 3u) * 8u;
            dport[off / 4] = (dport[off / 4] & ~(0xFFu << sh)) | ((uint32_t)v << sh);
            return true;
        }
        return false;
    }
    return false;
}


// Emulated ESP32 mask ROM: the window vectors as real Xtensa code (rom/vectors.S) and the ROM
// functions that bare-metal images call, implemented in C at their ROM addresses (ESP-IDF
// components/esp_rom/esp32/ld/esp32.rom.ld; SPIRead/SPIWrite/SPIEraseSector from Minespclone's
// platforms/nosdk32/ld/rom_addresses.ld). This file contains no Espressif ROM code.
//
// A ROM function is entered by CALL4/8/12 from windowed code: no ENTRY has run, so the arguments are
// in the caller's a(4n+2).. and the result goes back there. Costs are inferred (X32C.rom_*).
#include "esp32.h"
#include "x32_internal.h"
#include <string.h>
#include "../components/esp32_periph.h"

static const uint8_t vectors[] = {
#include "rom/vectors.inc"
};

#define G_TICKS_PER_US_PRO 0x3FFE01E0u
#define G_ROM_FLASHCHIP    0x3FFAE270u

static uint32_t callinc(void) { return (X.ps & X32_PS_CALLINC) >> X32_PS_CALLINC_SH; }
static uint32_t arg(int i)
{
    if (i < 6) return *x32_areg(callinc() * 4 + 2 + (unsigned)i);
    uint32_t c = 0;
    return x32_load(*x32_areg(1) + (uint32_t)(i - 6) * 4, 4, X.pc, &c);   // beyond six: caller's stack
}
static void rom_ret(uint32_t v)
{
    uint32_t n = callinc();
    if (n == 0) { uint32_t ra = *x32_areg(0); *x32_areg(2) = v; X.pc = ra; }
    else {
        uint32_t ra = *x32_areg(n * 4);
        *x32_areg(n * 4 + 2) = v;
        X.pc = (X.pc & 0xC0000000u) | (ra & 0x3FFFFFFFu);
    }
    if (x32_prof_on) x32_prof_ret(X.pc);
}
static void charge(uint64_t n) { x32_add_cycles(n, X32_C_ROM); }

static uint8_t rd8(uint32_t a) { uint32_t c = 0; uint8_t *p = x32_ram_ptr(a, 1); if (p) return *p; uint32_t w = x32_load(a & ~3u, 4, X.pc, &c); return (uint8_t)(w >> ((a & 3) * 8)); }

// ---- ets_printf ----
static void out_str(const char *s) { while (*s) { x32_uart_tx((uint8_t)*s++); charge(X32C.rom_printf_char); } }
static void rom_printf(void)
{
    uint32_t fmt = arg(0);
    int ai = 1;
    char buf[64];
    for (int guard = 0; guard < 4096; guard++) {
        uint8_t c = rd8(fmt++);
        if (!c) break;
        if (c != '%') { x32_uart_tx(c); charge(X32C.rom_printf_char); continue; }
        char spec[16]; int sl = 0; spec[sl++] = '%';
        uint8_t f = rd8(fmt++);
        while ((f == '-' || f == '0' || (f >= '1' && f <= '9') || f == 'l') && sl < 12) { if (f != 'l') spec[sl++] = (char)f; f = rd8(fmt++); }
        if (!f) break;
        if (f == '%') { x32_uart_tx('%'); continue; }
        spec[sl++] = (char)(f == 'p' ? 'x' : f); spec[sl] = 0;
        uint32_t v = arg(ai++);
        if (f == 's') {
            char sb[256]; int n = 0;
            for (; n < 255; n++) { uint8_t ch = rd8(v + (uint32_t)n); if (!ch) break; sb[n] = (char)ch; }
            sb[n] = 0;
            char big[512];
            snprintf(big, sizeof big, spec, sb);
            out_str(big);
            continue;
        }
        if (f == 'd' || f == 'i') snprintf(buf, sizeof buf, spec, (int)(int32_t)v);
        else if (f == 'c') snprintf(buf, sizeof buf, spec, (int)v);
        else if (f == 'u' || f == 'x' || f == 'X' || f == 'p' || f == 'o') snprintf(buf, sizeof buf, spec, (unsigned)v);
        else { buf[0] = '%'; buf[1] = (char)f; buf[2] = 0; }
        out_str(buf);
    }
    rom_ret(0);
}

// ---- SPI flash (ROM SPI1 routines) ----
static uint64_t flash_xfer_cycles(uint32_t bytes)
{
    uint32_t al = XE.flash_addr_lines ? (uint32_t)XE.flash_addr_lines : 1, dl = XE.flash_lines ? (uint32_t)XE.flash_lines : 1;
    uint64_t clocks = 8 + 24 / al + (uint32_t)XE.flash_dummy + (uint64_t)bytes * 8 / dl;
    uint32_t fmhz = XE.flash_mhz ? (uint32_t)XE.flash_mhz : 40;
    return clocks * XE.cpu_mhz / fmhz;
}
static void rom_spi_read(void)
{
    uint32_t addr = arg(0), dst = arg(1), len = arg(2);
    for (uint32_t i = 0; i < len; i++) {
        uint8_t b = addr + i < XE.flash_size ? XE.flash[addr + i] : 0xFF;
        uint8_t *p = x32_ram_ptr(dst + i, 1);
        if (p) *p = b;
    }
    // The ROM reads in 64-byte SPI transactions.
    uint64_t cyc = X32C.rom_call;
    for (uint32_t done = 0; done < len; done += 64) cyc += flash_xfer_cycles(len - done < 64 ? len - done : 64) + 40;
    charge(cyc);
    rom_ret(addr + len > XE.flash_size ? 1 : 0);
}
static void rom_spi_write(void)
{
    uint32_t addr = arg(0), src = arg(1), len = arg(2);
    uint32_t pages = 0, last = ~0u;
    for (uint32_t i = 0; i < len && addr + i < XE.flash_size; i++) {
        uint8_t *p = x32_ram_ptr(src + i, 1);
        XE.flash[addr + i] &= p ? *p : 0xFF;          // NOR: programming only clears bits
        if (((addr + i) >> 8) != last) { last = (addr + i) >> 8; pages++; }
    }
    charge(X32C.rom_call + (uint64_t)pages * 600 * XE.cpu_mhz + flash_xfer_cycles(len));   // ~0.6 ms per page (inferred)
    rom_ret(addr + len > XE.flash_size ? 1 : 0);
}
static void rom_spi_erase(void)
{
    uint32_t sec = arg(0);
    if ((uint64_t)sec * 4096 + 4096 <= XE.flash_size) memset(XE.flash + sec * 4096u, 0xFF, 4096);
    charge(X32C.rom_call + 22000ull * XE.cpu_mhz);                                              // ~22 ms per sector (inferred)
    rom_ret((uint64_t)sec * 4096 + 4096 <= XE.flash_size ? 0 : 1);
}

// ---- helpers working on guest RAM ----
static void rom_memcpy(int move)
{
    uint32_t d = arg(0), s = arg(1), n = arg(2);
    uint8_t *pd = x32_ram_ptr(d, n), *ps = x32_ram_ptr(s, n);
    if (pd && ps) memmove(pd, ps, n);
    else for (uint32_t i = 0; i < n; i++) { uint8_t *q = x32_ram_ptr(d + i, 1); if (q) *q = rd8(s + i); }
    (void)move;
    charge(X32C.rom_call + n);
    rom_ret(d);
}
static void rom_memset(void)
{
    uint32_t d = arg(0), v = arg(1), n = arg(2);
    uint8_t *pd = x32_ram_ptr(d, n);
    if (pd) memset(pd, (int)(v & 0xFF), n);
    charge(X32C.rom_call + n / 2);
    rom_ret(d);
}
static void rom_memcmp(void)
{
    uint32_t a = arg(0), b = arg(1), n = arg(2); int r = 0;
    for (uint32_t i = 0; i < n && !r; i++) r = (int)rd8(a + i) - (int)rd8(b + i);
    charge(X32C.rom_call + n * 2);
    rom_ret((uint32_t)r);
}
static void rom_strlen(void)
{
    uint32_t a = arg(0), n = 0;
    while (n < 0x100000 && rd8(a + n)) n++;
    charge(X32C.rom_call + n * 2);
    rom_ret(n);
}

static const char *exc_name(uint32_t c)
{
    switch (c) {
    case 0: return "IllegalInstruction"; case 2: return "InstructionFetchError"; case 3: return "LoadStoreError";
    case 5: return "Alloca (MOVSP)"; case 6: return "IntegerDivideByZero"; case 9: return "LoadStoreAlignment";
    case 20: return "InstFetchProhibited"; case 28: return "LoadProhibited"; case 29: return "StoreProhibited";
    case 32: return "Coprocessor0Disabled (FPU used with CPENABLE bit 0 clear)";
    default: return "?";
    }
}

static char halt_msg[256];
static void vector_trap(uint32_t off)
{
    if (off == 0x300 || off == 0x340 || off == 0x3C0) {
        snprintf(halt_msg, sizeof halt_msg, "%s exception %u (%s) at pc %08x, EXCVADDR %08x; the ROM vector has no handler",
                 off == 0x3C0 ? "double" : off == 0x340 ? "user" : "kernel", X.exccause, exc_name(X.exccause),
                 off == 0x3C0 ? X.depc : X.epc[1], X.excvaddr);
    } else if (off == 0x280) {
        snprintf(halt_msg, sizeof halt_msg, "BREAK at %08x (debug exception, no debugger)", X.epc[6]);
    } else {
        int lvl = off == 0x180 ? 2 : off == 0x1C0 ? 3 : off == 0x200 ? 4 : off == 0x240 ? 5 : 7;
        snprintf(halt_msg, sizeof halt_msg, "level-%d interrupt with no handler (VECBASE still in ROM), epc %08x", lvl, X.epc[lvl]);
    }
    x32_halt(halt_msg);
}

typedef struct { uint32_t addr; const char *name; void (*fn)(void); } rom_fn;

static void f_printf(void) { rom_printf(); }
static void f_delay(void) { uint32_t us = arg(0); uint32_t tpu = 0; uint8_t *p = x32_ram_ptr(G_TICKS_PER_US_PRO, 4); if (p) memcpy(&tpu, p, 4);
                            charge(X32C.rom_call + (uint64_t)us * tpu); rom_ret(0); }
static void f_set_freq(void) { uint32_t v = arg(0); uint8_t *p = x32_ram_ptr(G_TICKS_PER_US_PRO, 4); if (p) memcpy(p, &v, 4); XE.ticks_per_us_rom = v; charge(X32C.rom_call); rom_ret(0); }
static void f_get_freq(void) { uint32_t tpu = 0; uint8_t *p = x32_ram_ptr(G_TICKS_PER_US_PRO, 4); if (p) memcpy(&tpu, p, 4); charge(X32C.rom_call); rom_ret(tpu); }
static void f_reset(void) { if (!XE.stop) { XE.stop = 4; XE.reboot_cause = 3; } rom_ret(0); }     // SW_RESET: the chip reboots
static void f_i2c_w(void) { charge(X32C.rom_call + 40); rom_ret(0); }      // BBPLL / RF analog: values only matter on silicon
static void f_i2c_r(void) { charge(X32C.rom_call + 40); rom_ret(0); }
static void f_txone(void) { x32_uart_tx((uint8_t)arg(0)); charge(X32C.rom_printf_char); rom_ret(0); }
// uart_rx_one_char(uint8_t *c): 0 and the byte when UART0's RX FIFO has one, 1 when it is empty (ROM, esp32.rom.ld 0x400092d0)
static void f_rxone(void)
{
    uint32_t p = arg(0), c = 0;
    uint32_t st = esp32_periph_read(0x3FF4001Cu, XE.cycles, &c);        // UART_STATUS, RXFIFO_CNT in bits 7:0
    charge(X32C.rom_call);
    if (!(st & 0xFF)) { rom_ret(1); return; }
    uint8_t b = (uint8_t)esp32_periph_read(0x3FF40000u, XE.cycles, &c);
    x32_store(p, b, 1, X.pc, &c);
    rom_ret(0);
}
static void f_txflush(void) { charge(X32C.rom_call); rom_ret(0); }
static void f_ccount(void) { rom_ret(x32_ccount()); }
static void f_set_appcpu_boot_addr(void) { uint32_t v = arg(0); x32_peri_write(0x3FF00038u, v, X.pc); charge(X32C.rom_call); rom_ret(0); }   // DPORT_APPCPU_CTRL_D
static void f_nop0(void) { charge(X32C.rom_call); rom_ret(0); }
static void f_reset_reason(void) { charge(X32C.rom_call); rom_ret((uint32_t)x32_last_reset); }     // 1 POWERON_RESET, else the cause of the last reboot
static void f_xtal(void) { charge(X32C.rom_call); rom_ret(XE.xtal_mhz * 1000000u); }
static void f_cache_flush(void) { x32_cache_flush(); charge(X32C.rom_call); rom_ret(0); }     // Cache_Flush(cpu)
static void f_memcpy(void) { rom_memcpy(0); }
static void f_memmove(void) { rom_memcpy(1); }

static const rom_fn table[] = {
    { 0x40007d54, "ets_printf", f_printf },
    { 0x4000689C, "ets_set_appcpu_boot_addr", f_set_appcpu_boot_addr },
    { 0x40008534, "ets_delay_us", f_delay },
    { 0x40008550, "ets_update_cpu_frequency_rom", f_set_freq },
    { 0x4000855c, "ets_get_cpu_frequency", f_get_freq },
    { 0x4000824c, "software_reset", f_reset },
    { 0x400041a4, "rom_i2c_writeReg", f_i2c_w },
    { 0x40004148, "rom_i2c_readReg", f_i2c_r },
    { 0x40062ed8, "SPIRead", rom_spi_read },
    { 0x40062d50, "SPIWrite", rom_spi_write },
    { 0x40062ccc, "SPIEraseSector", rom_spi_erase },
    { 0x40009200, "uart_tx_one_char", f_txone },
    { 0x40007cf8, "ets_write_char_uart", f_txone },
    { 0x400092d0, "uart_rx_one_char", f_rxone },
    { 0x40009258, "uart_tx_flush", f_txflush },
    { 0x4000c050, "xthal_get_ccount", f_ccount },
    { 0x400067b0, "ets_intr_lock", f_nop0 },
    { 0x400067c4, "ets_intr_unlock", f_nop0 },
    { 0x400081d4, "rtc_get_reset_reason", f_reset_reason },
    { 0x40008588, "ets_get_detected_xtal_freq", f_xtal },
    { 0x40009a14, "Cache_Flush", f_cache_flush },
    { 0x4000c2c8, "memcpy", f_memcpy },
    { 0x4000c3c0, "memmove", f_memmove },
    { 0x4000c44c, "memset", rom_memset },
    { 0x4000c260, "memcmp", rom_memcmp },
    { 0x400014c0, "strlen", rom_strlen },
};

const char *x32_rom_name(uint32_t pc)
{
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++) if (table[i].addr == pc) return table[i].name;
    if (pc < X32_ROM0_BASE + 0x400) {
        static const char *vn[] = { "_WindowOverflow4", "_WindowUnderflow4", "_WindowOverflow8", "_WindowUnderflow8",
                                    "_WindowOverflow12", "_WindowUnderflow12" };
        uint32_t o = pc - X32_ROM0_BASE;
        if (o < 0x180) return vn[o / 0x40];
        return o >= 0x3C0 ? "_DoubleExceptionVector" : o >= 0x340 ? "_UserExceptionVector" : o >= 0x300 ? "_KernelExceptionVector"
             : o >= 0x2C0 ? "_NMIExceptionVector" : o >= 0x280 ? "_DebugExceptionVector" : "_LevelNInterruptVector";
    }
    return NULL;
}

int x32_rom_call(uint32_t pc)
{
    uint32_t off = pc - X32_ROM0_BASE;
    if (off < 0x400) {
        if (off == 0x180 || off == 0x1C0 || off == 0x200 || off == 0x240 || off == 0x280 || off == 0x2C0 ||
            off == 0x300 || off == 0x340 || off == 0x3C0) { vector_trap(off); return 1; }
        return 0;
    }
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++) {
        if (table[i].addr == pc) { table[i].fn(); return 1; }
    }
    static char msg[128];
    snprintf(msg, sizeof msg, "call to ROM address %08x, which esp32emu does not implement (a0 %08x)", pc, *x32_areg(callinc() * 4));
    x32_halt(msg);
    return 1;
}

void x32_rom_install(void)
{
    memset(x32_rom0, 0, sizeof x32_rom0);
    memcpy(x32_rom0, vectors, sizeof vectors);
    // ROM data the second-stage bootloader leaves behind for the app.
    uint32_t tpu = XE.cpu_mhz;
    uint8_t *p = x32_ram_ptr(G_TICKS_PER_US_PRO, 4); if (p) memcpy(p, &tpu, 4);
    XE.ticks_per_us_rom = tpu;
    // esp_rom_spiflash_chip_t g_rom_flashchip: device_id, chip_size, block_size, sector_size, page_size, status_mask
    uint32_t chip[6] = { 0x1640EF, XE.flash_size, 0x10000, 0x1000, 0x100, 0xFFFF };
    p = x32_ram_ptr(G_ROM_FLASHCHIP, sizeof chip); if (p) memcpy(p, chip, sizeof chip);
}

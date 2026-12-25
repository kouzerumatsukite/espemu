#include <stdlib.h>
#include "soc_internal.h"
#include "components/spi_flash_chip.h"
#include "components/spi0_flash.h"
#include "components/gpio_export.h"

// ---------------------------------------------------------------- SPI flash
uint32_t spi_flash_read(uint32_t addr, void *dst, uint32_t n)
{
    if (addr > E.flash_size || n > E.flash_size - addr) return 1;
    uint8_t *d = dst;
    for (uint32_t i = 0; i < n; i++) d[i] = E.flash[addr + i];
    return 0;
}

// Programmed-page count for the erase-time model: pages (256 B) holding any byte other than 0xFF.
// Tracked incrementally by the runtime mutation paths; code that rewrites E.flash directly
// (image loaders) calls flash_pages_invalidate() or simply replaces the buffer.
static uint8_t *pg_used;
static uint32_t pg_total, pg_count;
static const uint8_t *pg_flash;

static bool page_nonblank(uint32_t page)
{
    const uint8_t *p = E.flash + (size_t)page * 256u;
    for (uint32_t i = 0; i < 256u; i++) if (p[i] != 0xFF) return true;
    return false;
}
static void pages_rescan(void)
{
    uint32_t n = E.flash_size / 256u;
    free(pg_used);
    pg_used = calloc(n ? n : 1, 1);
    pg_total = n; pg_count = 0;
    if (!pg_used) { pg_flash = NULL; return; }
    for (uint32_t i = 0; i < n; i++) { pg_used[i] = page_nonblank(i); pg_count += pg_used[i]; }
    pg_flash = E.flash;
}
void flash_pages_invalidate(void) { pg_flash = NULL; }
uint32_t flash_programmed_pages(void)
{
    if (pg_flash != E.flash || pg_total != E.flash_size / 256u || !pg_used) pages_rescan();
    return pg_count;
}
static void pages_update(uint32_t addr, uint32_t n)
{
    if (!n || pg_flash != E.flash || pg_total != E.flash_size / 256u || !pg_used) return;   // rescanned on demand
    for (uint32_t pg = addr / 256u; pg <= (addr + n - 1u) / 256u && pg < pg_total; pg++) {
        uint8_t now = page_nonblank(pg);
        pg_count += (uint32_t)now - pg_used[pg];
        pg_used[pg] = now;
    }
}

// Count successful non-empty mutation requests, not reads or rejected commands.
// The prefix is a reproducible fault model, not an analog model of flash cells.
static uint32_t flash_cut_prefix(uint32_t addr, uint32_t n, bool erase)
{
    if (!n || !E.flash_cut_remaining || --E.flash_cut_remaining) return n;
    E.flash_cut_addr = addr;
    E.flash_cut_size = n;
    E.flash_cut_done = E.flash_cut_bytes < n ? E.flash_cut_bytes : n;
    E.flash_cut_erase = erase;
    E.flash_cut_fired = true;
    return E.flash_cut_done;
}

void spi_flash_cut_check(void)
{
    if (E.flash_cut_fired) longjmp(E.reset_jmp, RJ_FLASH_CUT);
}

uint32_t spi_flash_write(uint32_t addr, const void *src, uint32_t n)
{
    if (addr > E.flash_size || n > E.flash_size - addr) return 1;
    n = flash_cut_prefix(addr, n, false);
    const uint8_t *s = src;
    for (uint32_t i = 0; i < n; i++)
        E.flash[addr + i] &= s[i];   // NOR: program clears bits only
    E.flash_dirty = true;
    pages_update(addr, n);
    return 0;
}

uint32_t spi_flash_write_page(uint32_t addr, const void *src, uint32_t n)
{
    // The SPI chip's 256-byte buffer wraps at the page boundary. Treat the
    // transfer as ONE program operation, including wrapped bytes.
    uint32_t page = addr & ~0xFFu;
    if (page > E.flash_size || 256u > E.flash_size - page) return 1;
    n = flash_cut_prefix(addr, n, false);
    const uint8_t *s = src;
    for (uint32_t i = 0; i < n; i++)
        E.flash[page | ((addr + i) & 0xFFu)] &= s[i];
    E.flash_dirty = true;
    pages_update(page, 256u);
    return 0;
}

uint32_t spi_flash_erase(uint32_t addr, uint32_t n)
{
    if (addr > E.flash_size || n > E.flash_size - addr) return 1;
    n = flash_cut_prefix(addr, n, true);
    memset(E.flash + addr, 0xFF, n);
    E.flash_dirty = true;
    pages_update(addr, n);
    return 0;
}

static flash_chip_t flash_chip;

// SPI_CTRL read-mode bits -> opcode and lane counts the ESP8266 SPI0 uses for the READ command and the AHB cache.
static void spi0_read_mode(uint32_t ctrl, uint8_t *op, int *al, int *dl, int *addr_bits, int *dummy)
{
    if (ctrl & (1u << 24))      { *op = 0xEB; *al = 4; *dl = 4; *addr_bits = 32; *dummy = 4; }   // QIO: 24 + 8 mode bits
    else if (ctrl & (1u << 20)) { *op = 0x6B; *al = 1; *dl = 4; *addr_bits = 24; *dummy = 8; }   // QOUT
    else if (ctrl & (1u << 23)) { *op = 0xBB; *al = 2; *dl = 2; *addr_bits = 32; *dummy = 0; }   // DIO: 24 + 8 mode bits
    else if (ctrl & (1u << 14)) { *op = 0x3B; *al = 1; *dl = 2; *addr_bits = 24; *dummy = 8; }   // DOUT
    else if (ctrl & (1u << 13)) { *op = 0x0B; *al = 1; *dl = 1; *addr_bits = 24; *dummy = 8; }   // FASTRD
    else                        { *op = 0x03; *al = 1; *dl = 1; *addr_bits = 24; *dummy = 0; }
}

bool soc_flash_qe(void) { return (flash_chip.sr2 & FLASH_SR2_QE) != 0; }
void soc_flash_set_qe(bool on) { if (on) flash_chip.sr2 |= FLASH_SR2_QE; else flash_chip.sr2 &= (uint8_t)~FLASH_SR2_QE; }
uint32_t soc_flash_status(void) { return flash_chip.sr1 | (flash_chip.wel ? 2u : 0) | ((uint32_t)flash_chip.sr2 << 8); }

// ROM SPIFlashCnfig(): SPI_CTRL gets RESANDRES|SHARE_BUS|WP_REG, the mode bit for the image header's flash mode, and
// the clock divider (0x1000 = 80 MHz, else 0x0101/0x0202/0x0313 for 40/26.7/20 MHz); SPI_CLOCK gets the same divider.
// Measured (hwtest16, bare-metal image, header 40m DIO, read back on a real chip): SPI_CTRL = 0x00E8A313, SPI_CLOCK = 0x00003043.
// Bits 22 and 13 are set there too (13 = FASTRD; it does not change the read mode while a DIO/QIO/... bit is set). Only DIO was
// measured; the other modes are assumed to get the same extra bits.
static bool clk_from_ctrl;   // the last write went to SPI_CTRL: its divider bits set the flash clock (hwtest16 phases 8..10)
static void spi0_init_from_header(void)
{
    uint32_t mode = E.flash && E.flash_size > 3 ? E.flash[2] : 2, freq = E.flash && E.flash_size > 3 ? E.flash[3] & 15u : 0;
    if (E.flash_mhz) freq = E.flash_mhz == 80 ? 0xF : E.flash_mhz == 26 ? 1 : E.flash_mhz == 20 ? 2 : 0;
    else if (freq == 0) freq = 2;   // measured (hwtest10/15, bare-metal image, header 40m DIO): a refill takes 152 clocks at APB/4 (20 MHz at APB 80, 13 MHz at 52), not 40 MHz
    static const uint32_t mode_bit[4] = { 1u << 24, 1u << 20, 1u << 23, 1u << 14 };
    uint32_t f = freq == 0xF ? 1 : freq == 1 ? 3 : freq == 2 ? 4 : 2;
    uint32_t ctrl = 0x68A000u | mode_bit[mode < 4 ? mode : 2];
    ctrl |= f == 1 ? 0x1000u : (((f - 1) << 8) + f + (((f >> 1) - 1) << 4) - 1);
    peri[SPI0_CTRL_REG] = ctrl;
    peri[SPI0_CLOCK_REG] = f == 1 ? 0x80000000u : ((f - 1) << 12) | (((f >> 1) - 1) << 6) | (f - 1);   // /4 = 0x3043 (measured)
    // A real board (Minespclone power-cut probe, nosdk8266 build) read IO_MUX_CONF = 0x205 here with a 40m header: bits 0 and 2 plus bit 9.
    // Bit 9 is the HSPI sysclk bit (Arduino SPI.cpp setClockDivider sets/clears it, MicroPython hspi.c "Set bit 9 if 80MHz sysclock required"),
    // so firmware that never clears it runs HSPI at /1 whatever its divider says (hspi.c models that). Bit 8 is the SPI0 (flash) sysclk bit;
    // the ROM is assumed to set it itself for an 80 MHz header.
    peri[IOMUX_CONF_REG] = (E.iomux_conf_set ? E.iomux_conf_reset : 0x205u) | (f == 1 ? IOMUX_CONF_SPI0_SYSCLK : 0);
    clk_from_ctrl = false;
    peri[SPI0_USER_REG] = 4;                                 // SPI_CS_SETUP
    flash_chip_reset(&flash_chip, mode < 2);                 // the boot ROM enables QE for QIO/QOUT images
}

static void spi0_w_put(const uint8_t *b, uint32_t n, bool high)
{
    uint32_t base = SPI0 + 16 + (high ? 8 : 0);
    for (uint32_t i = 0; i < n && i < 64; i++) {
        uint32_t sh = (i & 3) * 8;
        peri[base + i / 4] = (peri[base + i / 4] & ~(0xFFu << sh)) | ((uint32_t)b[i] << sh);
    }
}
static void spi0_w_get(uint8_t *b, uint32_t n, bool high)
{
    uint32_t base = SPI0 + 16 + (high ? 8 : 0);
    for (uint32_t i = 0; i < n && i < 64; i++) b[i] = (uint8_t)(peri[base + i / 4] >> ((i & 3) * 8));
}

// SPI_USR: command / address / dummy / MOSI / MISO phases per SPI_USER and SPI_USER1/2, lanes per SPI_CTRL and SPI_USER.
static void spi0_user(void)
{
    uint32_t user = peri[SPI0 + 7], user1 = peri[SPI0 + 8], user2 = peri[SPI0 + 9], ctrl = peri[SPI0 + 2];
    uint8_t op = 0xFF, mosi[64], miso[64];
    bool have_cmd = (user >> 31) & 1;
    if (have_cmd) op = (uint8_t)(user2 & 0xFF);
    int abits = (user & (1u << 30)) ? (int)(user1 >> 26) + 1 : 0;
    uint32_t addr = abits ? (peri[SPI0 + 1] >> (32 - abits)) : 0;
    int dummy = (user & (1u << 29)) ? (int)(user1 & 0xFF) + 1 : 0;
    uint32_t nmosi = (user & (1u << 27)) ? (((user1 >> 17) & 0x1FF) + 8) / 8 : 0;
    uint32_t nmiso = (user & (1u << 28)) ? (((user1 >> 8) & 0x1FF) + 8) / 8 : 0;
    if (nmosi > 64) nmosi = 64;
    if (nmiso > 64) nmiso = 64;
    spi0_w_get(mosi, nmosi, (user >> 25) & 1);
    // Master lanes: FWRITE_* in SPI_USER shape what the master drives, the read-mode bits in SPI_CTRL what it samples.
    int al = (user & (1u << 15)) ? 4 : (user & (1u << 14)) ? 2 : 1;
    int dl = (ctrl & ((1u << 24) | (1u << 20))) ? 4 : (ctrl & ((1u << 23) | (1u << 14))) ? 2 : 1;
    if (nmosi && !nmiso) dl = (user & ((1u << 15) | (1u << 13))) ? 4 : (user & ((1u << 14) | (1u << 12))) ? 2 : 1;
    if (ctrl & (1u << 24)) al = 4; else if (ctrl & (1u << 23)) al = 2;
    memset(miso, 0xFF, sizeof miso);
    if (have_cmd) flash_chip_xfer(&flash_chip, op, addr, abits, al, dummy, dl, mosi, nmosi, miso, nmiso);
    if (nmiso) spi0_w_put(miso, nmiso, (user >> 24) & 1);
}

void soc_flash_command(uint32_t cmd)
{
    uint32_t addr = peri[SPI0 + 1] & 0xFFFFFF, len = peri[SPI0 + 1] >> 24;
    uint32_t ctrl = peri[SPI0 + 2];
    uint8_t buf[64], out[64];
    if (len > 64) len = 64;
    if (cmd & (1u << 31)) {                                 // READ: opcode and lanes from SPI_CTRL
        uint8_t op; int al, dl, ab, dm;
        spi0_read_mode(ctrl, &op, &al, &dl, &ab, &dm);
        memset(out, 0, sizeof out);
        flash_chip_xfer(&flash_chip, op, addr, ab, al, dm, dl, NULL, 0, out, len);
        spi0_w_put(out, 64, false);
    }
    if (cmd & (1u << 30)) flash_chip_xfer(&flash_chip, 0x06, 0, 0, 1, 0, 1, NULL, 0, out, 0);   // WREN
    if (cmd & (1u << 29)) flash_chip_xfer(&flash_chip, 0x04, 0, 0, 1, 0, 1, NULL, 0, out, 0);   // WRDI
    if (cmd & (1u << 28)) {                                 // RDID: manufacturer in the low byte of W0
        flash_chip_xfer(&flash_chip, 0x9F, 0, 0, 1, 0, 1, NULL, 0, out, 3);
        peri[SPI0 + 16] = out[0] | (out[1] << 8) | ((uint32_t)out[2] << 16);
    }
    if (cmd & (1u << 27)) {                                 // RDSR: SPI_RD_STATUS; with TWO_BYTE_STATUS_EN also SR2
        uint8_t s1, s2;
        flash_chip_xfer(&flash_chip, 0x05, 0, 0, 1, 0, 1, NULL, 0, &s1, 1);
        flash_chip_xfer(&flash_chip, 0x35, 0, 0, 1, 0, 1, NULL, 0, &s2, 1);
        peri[SPI0 + 4] = s1 | ((ctrl & (1u << 22)) ? (uint32_t)s2 << 8 : 0);
    }
    if (cmd & (1u << 26)) {                                 // WRSR: SPI_WR_STATUS
        uint32_t st = peri[SPI0 + 10];
        buf[0] = (uint8_t)st; buf[1] = (uint8_t)(st >> 8);
        flash_chip_xfer(&flash_chip, 0x01, 0, 0, 1, 0, 1, buf, (ctrl & (1u << 22)) ? 2 : 1, out, 0);
    }
    if (cmd & (1u << 25)) {                                 // PP: up to 64 bytes from W0
        spi0_w_get(buf, len, false);
        flash_chip_xfer(&flash_chip, 0x02, addr, 24, 1, 0, 1, buf, len, out, 0);
    }
    if (cmd & (1u << 24)) flash_chip_xfer(&flash_chip, 0x20, addr, 24, 1, 0, 1, NULL, 0, out, 0);   // SE
    if (cmd & (1u << 23)) flash_chip_xfer(&flash_chip, 0xD8, addr, 24, 1, 0, 1, NULL, 0, out, 0);   // BE
    if (cmd & (1u << 22)) flash_chip_xfer(&flash_chip, 0xC7, 0, 0, 1, 0, 1, NULL, 0, out, 0);       // CE
    if (cmd & (1u << 21)) flash_chip_xfer(&flash_chip, 0xB9, 0, 0, 1, 0, 1, NULL, 0, out, 0);       // DP
    if (cmd & (1u << 20)) {                                 // RES: electronic signature in W0
        flash_chip_xfer(&flash_chip, 0xAB, 0, 0, 1, 0, 1, NULL, 0, out, 1);
        peri[SPI0 + 16] = out[0];
    }
    if (cmd & (1u << 18)) spi0_user();
    peri[SPI0] = 0;
}

// Emit bit-level SPI0 flash bus transitions on GPIO6..11 when those pins are monitored by gpio_export.
// ESP8266 SPI0 pinout: GPIO6=CLK, GPIO7=IO1(MISO), GPIO8=IO0(MOSI), GPIO10=IO2(WP), GPIO9=IO3(HD), GPIO11=CS0#
// (GPIO9 = IO3 measured on a NodeMCU v3, issue #89; pvvx eagle_soc.h: SD_DATA2 = SPIHD, SD_DATA3 = SPIWP).
static inline void spi0_emit_pin(uint64_t tick, uint32_t mask, int *cur, int pin, int lv)
{
    int bit = lv ? 1 : 0;
    if (cur[pin] != bit) {
        cur[pin] = bit;
        if (mask & (1u << pin)) gpio_export_edge(tick, pin, bit, 'u');
    }
}

static void spi0_emit_waveforms(uint64_t start_tick, uint32_t ticks_per_clk,
                                uint8_t op, uint32_t addr, int addr_bits, int addr_lanes,
                                int dummy, int data_lanes, const uint8_t *miso, uint32_t n)
{
    uint32_t mask = g_gpio_pin_mask & 0x0FC0u;
    if (!mask) return;
    if (ticks_per_clk < 2) ticks_per_clk = 2;
    uint32_t half = ticks_per_clk / 2;
    uint64_t t = start_tick;
    int cur[12];
    for (int i = 0; i < 12; i++) cur[i] = -1;

    // CS0# low, CLK low
    spi0_emit_pin(t, mask, cur, 11, 0);
    spi0_emit_pin(t, mask, cur, 6, 0);

    // 8-bit opcode (always 1-lane on IO0 = GPIO8)
    for (int i = 7; i >= 0; i--) {
        spi0_emit_pin(t, mask, cur, 8, (op >> i) & 1);
        t += half;
        spi0_emit_pin(t, mask, cur, 6, 1);
        t += ticks_per_clk - half;
        spi0_emit_pin(t, mask, cur, 6, 0);
    }

    // Address + optional mode bits (MSB-first across addr_lanes)
    uint32_t a_val = (addr_bits == 32) ? ((addr & 0xFFFFFFu) << 8) : (addr & 0xFFFFFFu);
    int a_step = (addr_lanes == 4) ? 4 : (addr_lanes == 2) ? 2 : 1;
    for (int pos = addr_bits - a_step; pos >= 0; pos -= a_step) {
        uint32_t nib = (a_val >> pos) & ((1u << a_step) - 1u);
        if (a_step == 1) {
            spi0_emit_pin(t, mask, cur, 8, (int)(nib & 1u));
        } else if (a_step == 2) {
            spi0_emit_pin(t, mask, cur, 8, (int)(nib & 1u));
            spi0_emit_pin(t, mask, cur, 7, (int)((nib >> 1) & 1u));
        } else {
            spi0_emit_pin(t, mask, cur, 8, (int)(nib & 1u));
            spi0_emit_pin(t, mask, cur, 7, (int)((nib >> 1) & 1u));
            spi0_emit_pin(t, mask, cur, 10, (int)((nib >> 2) & 1u));
            spi0_emit_pin(t, mask, cur, 9, (int)((nib >> 3) & 1u));
        }
        t += half;
        spi0_emit_pin(t, mask, cur, 6, 1);
        t += ticks_per_clk - half;
        spi0_emit_pin(t, mask, cur, 6, 0);
    }

    // Dummy clocks
    for (int d = 0; d < dummy; d++) {
        t += half;
        spi0_emit_pin(t, mask, cur, 6, 1);
        t += ticks_per_clk - half;
        spi0_emit_pin(t, mask, cur, 6, 0);
    }

    // Data bytes (MSB-first across data_lanes)
    int d_step = (data_lanes == 4) ? 4 : (data_lanes == 2) ? 2 : 1;
    for (uint32_t bi = 0; bi < n; bi++) {
        uint8_t b = miso[bi];
        for (int pos = 8 - d_step; pos >= 0; pos -= d_step) {
            uint32_t nib = (b >> pos) & ((1u << d_step) - 1u);
            if (d_step == 1) {
                spi0_emit_pin(t, mask, cur, 7, (int)(nib & 1u));
            } else if (d_step == 2) {
                spi0_emit_pin(t, mask, cur, 8, (int)(nib & 1u));
                spi0_emit_pin(t, mask, cur, 7, (int)((nib >> 1) & 1u));
            } else {
                spi0_emit_pin(t, mask, cur, 8, (int)(nib & 1u));
                spi0_emit_pin(t, mask, cur, 7, (int)((nib >> 1) & 1u));
                spi0_emit_pin(t, mask, cur, 10, (int)((nib >> 2) & 1u));
                spi0_emit_pin(t, mask, cur, 9, (int)((nib >> 3) & 1u));
            }
            t += half;
            spi0_emit_pin(t, mask, cur, 6, 1);
            t += ticks_per_clk - half;
            spi0_emit_pin(t, mask, cur, 6, 0);
        }
    }

    // CS0# high (end of transaction)
    spi0_emit_pin(t, mask, cur, 11, 1);
}

// Measured (hwtest16): SPI_CLOCK sets the flash clock (0x80000000 = /1, 0x1001 = /2, 0x3043 = /4, 0x70C7 = /8, 0xF1CF = /16,
// prescaler 1 + N 1 = /4), and SPI_CLOCK = 0 gives /1. Writing SPI_CTRL afterwards switches to its divider (bit 12 = /1, else
// bits 11:8 + 1): with the same final register values, CLOCK=0 then CTRL=0x00E8A313 refilled at /4, CLOCK=0 alone at /1.
// Whether the CTRL write also rewrites the SPI_CLOCK word is not known (not read back), so the register is left as written.
void spi0_clock_written(uint32_t off) { clk_from_ctrl = off == 0x208; }

uint32_t spi0_clock_div(void)
{
    if (clk_from_ctrl) {
        uint32_t ctrl = peri[SPI0_CTRL_REG];
        return (ctrl & 0x1000u) ? 1u : (((ctrl >> 8) & 0xFu) + 1u);
    }
    uint32_t clk = peri[SPI0_CLOCK_REG];
    if (clk & 0x80000000u) return 1;
    return (((clk >> 18) & 0x1FFFu) + 1u) * (((clk >> 12) & 0x3Fu) + 1u);
}

static uint32_t spi0_misreads;

void spi0_icache_read(uint32_t flash_off, uint8_t *dst, uint32_t n, uint64_t start_tick, uint32_t ticks_per_clk)
{
    uint32_t ctrl = peri[SPI0_CTRL_REG];
    uint8_t op; int al, dl, ab, dm;
    spi0_read_mode(ctrl, &op, &al, &dl, &ab, &dm);
    memset(dst, 0xFF, n);
    flash_chip_xfer(&flash_chip, op, flash_off, ab, al, dm, dl, NULL, 0, dst, n);
    // Measured on one real ESP8266 (Wemos-class board, Minespclone powercut probe): SPI0_CLOCK = 0x80000000 (/1) alone returned
    // wrong program words (99.7 %, first word 0x0 where 0x4000c538 was expected); with IO_MUX_CONF (0x60000800) bit 8 also set,
    // or the Espressif sequence, the reads were right. 40 MHz and the ROM clock read right. The wrong VALUES are not
    // characterised beyond that first word: zeros here are a stand-in, not a measured pattern.
    if (!E.lax_flash80 && spi0_clock_div() == 1 && !(peri[IOMUX_CONF_REG] & IOMUX_CONF_SPI0_SYSCLK)) {
        memset(dst, 0, n);
        if (spi0_misreads++ == 0)
            ev_log("flash refill at /1 (80 MHz) without IO_MUX_CONF bit 8 (0x60000800): returns wrong words like the measured board; "
                   "set the bit (Espressif way) or use --lax-flash-80");
    }
    if (gpio_export_active() && (g_gpio_pin_mask & 0x0FC0u)) {
        spi0_emit_waveforms(start_tick, ticks_per_clk, op, flash_off, ab, al, dm, dl, dst, n);
    }
}

// Reset: the chip model follows --flash-qe, SPI_CTRL comes from the image header.
void spi0_reset(void)
{
    flash_chip.strict_qe = E.flash_qe_strict;
    spi0_init_from_header();
}

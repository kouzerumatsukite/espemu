#include "soc_internal.h"
#include "components/hspi.h"
#include "components/gpio.h"
#include "components/ssd1306.h"
#include "components/tft_spi.h"
#include "components/gpio_expander.h"

// ---- HSPI (SPI1 @ 0x60000100) + External SPI TFT Component (src/components/tft_spi.c) ----
#define SPI1 (0x100 / 4)

uint64_t hspi_tx_bytes = 0;

void soc_hspi_stats(uint64_t *tx_bytes, uint64_t *pixels)
{
    if (tx_bytes) *tx_bytes = hspi_tx_bytes;
    if (pixels) *pixels = tft_spi_pixel_count();
}

static void hspi_done(void);
static bool hspi_sck_too_fast(void);
// ---- HSPI master engine ----
// Register map and bit meanings follow pvvx/esp8266web include/hw/spi_register.h. A USR transaction runs
// COMMAND -> ADDR -> DUMMY -> (MOSI then MISO, or MOSI+MISO together with DOUTDIN). Command and address go out
// MSB first (ADDR is left aligned in SPI_ADDR); data comes from / goes to W0..W15 (W8.. with *_HIGHPART) using
// WR/RD_BIT_ORDER (CTRL bits 26/25) and WR/RD_BYTE_ORDER (USER bits 11/10). Widths: DUAL/DIO = 2, QUAD/QIO = 4
// (USER bits 12..15 for writes, CTRL bits 14/20/23/24 for reads). The transfer takes
// beats * 2 * (CLKDIV_PRE+1)(CLKCNT_N+1) ticks (160 ticks/us, APB 80 MHz), or 2 ticks/beat with CLK_EQU_SYSCLK
// (SPI_CLOCK bit 31 or GPIO_MUX_CFG bit 9); SPI_USR stays set in SPI_CMD until then.
#define H_CMD    0
#define H_ADDR   1
#define H_CTRL   2
#define H_CTRL2  5
#define H_CLOCK  6
#define H_USER   7
#define H_USER1  8
#define H_USER2  9
#define H_SLAVE  12
#define H_W0     16
#define HSPI_MAXBITS 640

static soc_hspi_slave_fn hspi_slave_fn;
static void *hspi_slave_ctx;
static uint64_t hspi_busy_until;

void soc_hspi_set_slave(soc_hspi_slave_fn fn, void *ctx) { hspi_slave_fn = fn; hspi_slave_ctx = ctx; }

static uint32_t hspi_beat_in(int phase, uint32_t out, int width)
{
    if (hspi_slave_fn) return hspi_slave_fn(hspi_slave_ctx, phase, out, width) & ((1u << width) - 1);
    return pin_level(12) ? (1u << width) - 1 : 0;      // no slave: MISO (GPIO12) as the pin reads
}

// APB clocks per SPI clock beat (1 with CLK_EQU_SYSCLK).
static uint64_t hspi_clk_apb(void)
{
    uint32_t clk = peri[SPI1 + H_CLOCK];
    // IO_MUX_CONF bit 9 does NOT speed HSPI up (board: 512 bits still took 13.1 us at 40 MHz with it set), so only CLOCK bit 31 counts.
    if (clk & (1u << 31)) return 1;
    uint64_t pre = ((clk >> 18) & 0x1FFF) + 1, n = ((clk >> 12) & 0x3F) + 1;
    return pre * n;
}
// Ticks for 'h' half APB clocks.
static uint64_t half_apb_ticks(uint64_t h) { return (h * 80000ull + E.apb_khz / 2) / E.apb_khz; }

static inline int hspi_get_bit(int k, bool byte_be, bool lsb, int base_words)
{
    int i = k >> 3, w = i >> 2, sh = byte_be ? (3 - (i & 3)) * 8 : (i & 3) * 8;
    if (base_words + w >= 16) return 0;
    uint8_t b = (uint8_t)(peri[SPI1 + H_W0 + base_words + w] >> sh);
    return (b >> (lsb ? (k & 7) : 7 - (k & 7))) & 1;
}

static inline void hspi_put_bit(int k, int v, bool byte_be, bool lsb, int base_words)
{
    int i = k >> 3, w = i >> 2, sh = byte_be ? (3 - (i & 3)) * 8 : (i & 3) * 8;
    if (base_words + w >= 16) return;
    uint32_t *r = &peri[SPI1 + H_W0 + base_words + w];
    uint32_t m = 1u << (sh + (lsb ? (k & 7) : 7 - (k & 7)));
    *r = v ? (*r | m) : (*r & ~m);
}

// Drive nb bits (one per array entry, MSB first) at the given width; returns received bits in rx[] if non-NULL.
// Width-1 phases are also decoded to bytes for the attached TFT / OLED.
static uint64_t hspi_phase(int phase, const uint8_t *tx, uint8_t *rx, int nb, int width, bool feed, bool fdual,
                           int fdual_ssd, int st_active, int st_dc, int ssd_active, int ssd_dc)
{
    uint64_t beats = 0;
    uint32_t acc = 0; int nacc = 0;
    for (int k = 0; k < nb; k += width, beats++) {
        uint32_t out = 0;
        for (int j = 0; j < width; j++) out = (out << 1) | ((k + j < nb && tx) ? tx[k + j] : 0);
        uint32_t in = hspi_beat_in(phase, out, width);
        if (rx) for (int j = 0; j < width && k + j < nb; j++) rx[k + j] = (in >> (width - 1 - j)) & 1;
        if (!feed) continue;
        if (width == 1) {
            acc = (acc << 1) | out; nacc++;
            if (nacc == 8) {
                hspi_tx_bytes++;
                if (st_active) tft_spi_feed_byte((uint8_t)acc, st_dc);
        soc_hc595_hspi_byte((uint8_t)acc);
                if (ssd_active) ssd1306_spi_byte((uint8_t)acc, ssd_dc);
                soc_hc595_hspi_byte((uint8_t)acc);
                acc = 0; nacc = 0;
            }
        } else if (width == 2 && fdual) {           // 2 bits/clock: high bit -> GPIO12 (MISO), low -> GPIO13 (MOSI)
            int miso_lv = (out >> 1) & 1, mosi_lv = out & 1;
            if (fdual_ssd == 1)      soc_i2c_feed(mosi_lv, miso_lv);   // SDA=13, SCL=12
            else if (fdual_ssd == 2) soc_i2c_feed(miso_lv, mosi_lv);   // SDA=12, SCL=13 (swapped)
            if ((k & 7) == 6) hspi_tx_bytes++;
        }
    }
    if (feed && width == 1 && nacc) {              // partial byte: pad with zeros
        acc <<= 8 - nacc;
        hspi_tx_bytes++;
        if (st_active) tft_spi_feed_byte((uint8_t)acc, st_dc);
        if (ssd_active) ssd1306_spi_byte((uint8_t)acc, ssd_dc);
    }
    return beats;
}

void soc_hspi_command(uint32_t cmd)
{
    if (!(cmd & (1u << 18))) return; // SPIUSR / SPIBUSY
    uint32_t ctrl  = peri[SPI1 + H_CTRL];
    uint32_t user  = peri[SPI1 + H_USER];
    uint32_t user1 = peri[SPI1 + H_USER1];
    uint32_t user2 = peri[SPI1 + H_USER2];
    int st_dc = 1;
    bool st_active = tft_spi_hspi_active(gpio_out, &st_dc) && !hspi_sck_too_fast();
    extern bool ssd_hspi_active_check(int *dc_out);
    int ssd_dc_val = 1;
    bool ssd_active = ssd_hspi_active_check(&ssd_dc_val);
    bool fdual = (user & (1u << 12)) != 0;                 // SPI_FWRITE_DUAL
    int  fdual_ssd = fdual ? soc_fdual_ssd_map() : 0;
#define PH(ph, tx, rx, nb, w, feed) hspi_phase(ph, tx, rx, nb, w, feed, fdual && (ph) == HSPI_PH_DATA, fdual_ssd, st_active, st_dc, ssd_active, ssd_dc_val)

    static uint8_t tx[HSPI_MAXBITS], rx[HSPI_MAXBITS];
    uint64_t beats = 0;
    if (user & (1u << 5)) beats += (peri[SPI1 + H_CTRL2] & 0xF) + 1;          // CS_SETUP: setup_time + 1
    if (user & (1u << 31)) {                                                  // USR_COMMAND, 1 bit/clock
        int n = (int)((user2 >> 28) & 0xFu) + 1;
        for (int i = 0; i < n; i++) tx[i] = (user2 >> (n - 1 - i)) & 1;
        beats += PH(HSPI_PH_CMD, tx, NULL, n, 1, true);
    }
    if (user & (1u << 30)) {                                                  // USR_ADDR (left aligned in SPI_ADDR)
        int n = (int)((user1 >> 26) & 0x3Fu) + 1;
        if (n > 32) n = 32;
        uint32_t a = peri[SPI1 + H_ADDR];
        for (int i = 0; i < n; i++) tx[i] = (a >> (31 - i)) & 1;
        int w = (user & (1u << 15)) ? 4 : (user & (1u << 14)) ? 2 : 1;        // FWRITE_QIO / FWRITE_DIO
        beats += PH(HSPI_PH_ADDR, tx, NULL, n, w, w == 1);
    }
    if (user & (1u << 29)) beats += ((user1 & 0xFFu) + 1);                    // USR_DUMMY: dummy cycles
    bool wr_be = (user & (1u << 11)) != 0, rd_be = (user & (1u << 10)) != 0;
    bool wr_lsb = (ctrl & (1u << 26)) != 0, rd_lsb = (ctrl & (1u << 25)) != 0;
    int  mosi_base = (user & (1u << 25)) ? 8 : 0, miso_base = (user & (1u << 24)) ? 8 : 0;
    bool duplex = (user & 1u) != 0;
    int  rw = (ctrl & (1u << 24)) ? 4 : (ctrl & (1u << 20)) ? 4 : (ctrl & (1u << 23)) ? 2 : (ctrl & (1u << 14)) ? 2 : 1;
    int  ww = (user & ((1u << 15) | (1u << 13))) ? 4 : (user & ((1u << 14) | (1u << 12))) ? 2 : 1;
    int  nm = 0, nr = 0;
    if (user & (1u << 27)) {                                                  // USR_MOSI
        nm = (int)((user1 >> 17) & 0x1FFu) + 1;
        if (nm > HSPI_MAXBITS) nm = HSPI_MAXBITS;
        for (int i = 0; i < nm; i++) tx[i] = (uint8_t)hspi_get_bit(i, wr_be, wr_lsb, mosi_base);
    }
    if (user & (1u << 28)) {
        nr = (int)((user1 >> 8) & 0x1FFu) + 1;
        if (nr > HSPI_MAXBITS) nr = HSPI_MAXBITS;
    }
    if (nm && duplex) {                          // DOUTDIN: MISO is sampled during the MOSI phase and overwrites the buffer
        beats += PH(HSPI_PH_DATA, tx, rx, nm, ww, ww == 1 || fdual);
        for (int i = 0; i < nm; i++) hspi_put_bit(i, rx[i], rd_be, rd_lsb, miso_base);
        if (nr) {                                // measured on silicon: USR_MISO on top of DOUTDIN adds a MISO phase of nr clocks
            memset(tx, 0, (size_t)nr);
            beats += PH(HSPI_PH_READ, tx, rx, nr, rw, false);
            for (int i = 0; i < nr; i++) hspi_put_bit(i, rx[i], rd_be, rd_lsb, miso_base);
        }
    } else {
        if (nm) beats += PH(HSPI_PH_DATA, tx, NULL, nm, ww, ww == 1 || fdual);
        if (nr) {
            memset(tx, 0, (size_t)nr);
            beats += PH(HSPI_PH_READ, tx, rx, nr, rw, false);
            for (int i = 0; i < nr; i++) hspi_put_bit(i, rx[i], rd_be, rd_lsb, miso_base);
        }
    }
#undef PH
    // Measured on silicon (24 MS/s capture of CS/CLK/MOSI at 100 kHz and 1 MHz): CS falls at the start of the transfer, the first
    // rising CLK edge follows 1.5 clocks later with CS_SETUP set (0.5 without), and CS rises with the last falling CLK edge, but
    // SPI_USR stays set for about 6.5 more clocks (independent of CS_HOLD and SPI_CS_HOLD_TIME, which are not modelled).
    uint64_t start = E.tick > hspi_busy_until ? E.tick : hspi_busy_until;
    hspi_busy_until = start + half_apb_ticks(2 * beats * hspi_clk_apb() + 13 * hspi_clk_apb());   // beats + 6.5 trailing clocks
    if (hspi_busy_until <= E.tick) { hspi_done(); return; }
    peri[SPI1 + H_CMD] |= (1u << 18);              // SPI_USR stays set until the clocks have run
    soc_schedule();
}

// Called from the scheduler once the transfer's clocks have elapsed.
static void hspi_done(void)
{
    hspi_busy_until = 0;
    peri[SPI1 + H_CMD] &= ~(1u << 18);
    peri[SPI1 + H_SLAVE] |= 1u << 4;               // SPI_TRANS_DONE
    if (peri[SPI1 + H_SLAVE] & (1u << 9)) irq_raise_edge(INUM_SPI);   // SPI_TRANS_DONE_EN
}

// HSPI registers as the boot ROM leaves them: measured on a real ESP8266 (Minespclone TFT probe v1, read before anything touched HSPI).
// CLOCK = 0x80003043: the sysclk bit is set, so the bus runs at 80 MHz until firmware writes the register.
static const struct { uint32_t off, v; } hspi_rom_regs[] = {
    { 0x08, 0x28b313 }, { 0x0c, 0x5fff0120 }, { 0x14, 0x11 }, { 0x18, 0x80003043 }, { 0x1c, 0x80000044 }, { 0x20, 0x5c000000 },
    { 0x24, 0x70000000 }, { 0x2c, 0x1e }, { 0x30, 0x200 }, { 0x34, 0x2000000 },
};
void hspi_reset(void)
{
    hspi_busy_until = 0;
    if (E.lax_hspi) return;
    for (unsigned i = 0; i < sizeof hspi_rom_regs / sizeof hspi_rom_regs[0]; i++) peri[(0x100 + hspi_rom_regs[i].off) / 4] = hspi_rom_regs[i].v;
}

// INFERRED, not proven. On the board (TFT probes v1/v2) a CLOCK write failed, reading back 0 (= 80 MHz), whenever HSPI CTRL (0x08) was still
// non-zero (the ROM's 0x28b313): v1 steps 5, 6 and v2 steps 1, 4, 7 failed (CLOCK written first, CTRL cleared after, or ROM registers restored);
// hspiClean() (CTRL cleared first, CLOCK second) always worked, also straight from the ROM state (v1 step 2: 513850 ns for 512 bits = 1 MHz).
// A rule "lost while CLOCK still holds the ROM value (bit 31)" does NOT fit v1 step 2 and is not used. Probe v3 would test this one.
// A write that itself sets bit 31 (restoring the ROM value) always sticks. --hspi-clock-lost off disables it.
uint32_t hspi_clock_write(uint32_t v)
{
    if (E.lax_hspi || E.hspi_clock_lost || (v & (1u << 31))) return v;
    return peri[SPI1 + H_CTRL] ? 0 : v;
}

// The ST7735 model has no speed limit of its own; the board showed 40 MHz works and a full 80 MHz clock gives a white screen (nothing in
// between was measured), so bytes sent at sysclk are not accepted by it.
static bool hspi_sck_too_fast(void) { return !E.lax_hspi && hspi_clk_apb() == 1; }

// SPI1 CMD as read: SPI_USR while the transfer is clocking.
uint32_t hspi_read_cmd(uint32_t backing)
{
    return (backing & ~(1u << 18)) | ((hspi_busy_until && E.tick < hspi_busy_until) ? (1u << 18) : 0);
}

uint64_t hspi_due(void) { return hspi_busy_until ? hspi_busy_until : UINT64_MAX; }

void hspi_event(uint64_t now)
{
    if (hspi_busy_until && now >= hspi_busy_until) hspi_done();
}

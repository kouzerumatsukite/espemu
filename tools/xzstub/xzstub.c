// ESP8266 flasher stub with an LZMA ("xz") decoder.
//
// Loaded into RAM through the ROM bootloader (MEM_BEGIN/MEM_DATA/MEM_END) like the esptool stub.  It speaks
// the same SLIP framing and the same request/response layout as the ROM loader and esptool's stub, and adds
// three commands that take a raw LZMA1 stream (the payload of a `.lzma` file without its 13 byte header):
//
//   0xD8 XZ_BEGIN  u32 flash_offset, u32 out_size, u32 in_size, u32 props|dict_log2<<8
//   0xD9 XZ_DATA   u32 seq, then up to 1024 bytes of the stream (checksum field covers the stream bytes)
//   0xDA XZ_END    response val = CRC-32 of the data that was written
//   0xDB XZ_BADLIST reply data: u32 count + that many sector addresses that could not be written (tolerant mode)
//   0xDC XZ_SKIP   list of u32 sector addresses never to touch (their data is dropped)
//   XZ_BEGIN may carry a fifth word: bit 0 = keep going past sectors that fail or time out
//
// Other supported commands: SPI_SET_PARAMS (0x0B), FLASH_END (0x04), READ_REG (0x0A), CHANGE_BAUD (0x0F).
// Decoded data is written to flash one 4 KiB sector at a time.  A sector that already holds the new data
// is left alone, a sector that only needs bits cleared is programmed without an erase, and all-0xFF pages
// are never programmed.  UART RX runs from an interrupt into a ring buffer so the host can already send
// the next block while the stub decodes and programs the previous one.
#include <stdint.h>
#include <stddef.h>
#include "lzma_dec.h"

#define REG(a) (*(volatile uint32_t *)(a))
#define UART_FIFO      0x60000000u
#define UART_INT_ST    0x60000008u
#define UART_INT_ENA   0x6000000Cu
#define UART_INT_CLR   0x60000010u
#define UART_CLKDIV    0x60000014u
#define UART_STATUS    0x6000001Cu
#define UART_CONF1     0x60000024u

// ROM functions (addresses from the ESP8266 ROM, same ones the esptool stub calls)
typedef void (*isr_t)(void *);
extern void ets_isr_attach(int n, isr_t fn, void *arg);
extern void ets_isr_unmask(uint32_t mask);
extern void ets_delay_us(uint32_t us);
extern void uart_div_modify(int uart, uint32_t div);
extern void SelectSpiFunction(void);
extern void spi_flash_attach(void);
extern int  SPIUnlock(void);
extern int  SPIParamCfg(uint32_t id, uint32_t size, uint32_t block, uint32_t sector, uint32_t page, uint32_t mask);
extern int  SPIEraseSector(uint32_t sector);
extern int  SPIEraseBlock(uint32_t block);
extern int  SPIWrite(uint32_t addr, const void *src, uint32_t len);
extern int  SPIRead(uint32_t addr, void *dst, uint32_t len);

#define CMD_FLASH_END    0x04
#define CMD_READ_REG     0x0A
#define CMD_SET_PARAMS   0x0B
#define CMD_CHANGE_BAUD  0x0F
#define CMD_XZ_BEGIN     0xD8
#define CMD_XZ_DATA      0xD9
#define CMD_XZ_END       0xDA
#define CMD_XZ_BADLIST   0xDB
#define CMD_XZ_SKIP      0xDC

#define ERR_INVALID_CMD  0x05
#define ERR_CHECKSUM     0x07
#define ERR_FLASH_WRITE  0x09
#define ERR_BAD_PARAM    0x20
#define ERR_DECODE       0x21
#define ERR_SEQ          0x22
#define ERR_STATE        0x23
#define ERR_OVERFLOW     0x24
#define ERR_TRUNCATED    0x25
#define ERR_TOO_MANY_BAD 0x26

#define DICT_SIZE   32768u
#define SECTOR      4096u
#define BLOCK       65536u
#define PAGE        256u
// SPI0 (flash) registers.  Erase and program are driven directly so every wait can have a timeout; the ROM
// functions poll the status register forever when a sector never finishes.
#define SPI_CMD        0x60000200u
#define SPI_ADDR       0x60000204u
#define SPI_STATUS     0x60000210u
#define SPI_W0         0x60000240u
#define SPI_CMD_WREN   (1u << 30)
#define SPI_CMD_RDSR   (1u << 27)
#define SPI_CMD_PP     (1u << 25)
#define SPI_CMD_SE     (1u << 24)
#define SPI_CMD_BE     (1u << 23)
#define T_SECTOR_US    1500000u    // datasheet maximum is 0.4 s
#define T_BLOCK_US     4000000u    // datasheet maximum is 2 s
#define T_PAGE_US      50000u      // datasheet maximum is 3 ms
#define MAX_BAD        16
#define MAX_SKIP       32

#define RING_SIZE   4096u
#define PKT_MAX     1100u
#define BLOCK_MAX   1024u

extern uint32_t _bss_start, _bss_end;

static uint8_t  ring[RING_SIZE] __attribute__((aligned(4)));
static volatile uint32_t ring_head, ring_tail;
static volatile uint32_t rx_overflow;

static uint8_t  pkt[PKT_MAX] __attribute__((aligned(4)));
static uint8_t  dict[DICT_SIZE] __attribute__((aligned(4)));
static uint16_t probs[LZMA_NUM_PROBS];
static uint8_t  cmp[SECTOR] __attribute__((aligned(4)));
static uint8_t  inbuf[BLOCK_MAX + 2 * LZMA_NEED_IN] __attribute__((aligned(4)));

static lzma_t dec;
static struct {
    int active, started;
    uint32_t base, out_size, in_size, in_got, seq;
    uint32_t in_pos, in_have, flushed, crc, erased_end;
    int error, tolerant, nbad;
    uint32_t bad[MAX_BAD];
} job;
static uint32_t skip_list[MAX_SKIP];
static uint32_t nskip;

// The lx106 core has no divide instruction and the toolchain's libgcc lacks the helpers, so provide them.
// (Used only for lc/lp/pb parsing and the baud calculation; speed does not matter.)
uint32_t __udivsi3(uint32_t a, uint32_t b)
{
    uint32_t q = 0, r = 0;
    for (int i = 31; i >= 0; --i) {
        r = (r << 1) | ((a >> i) & 1);
        if (r >= b) { r -= b; q |= 1u << i; }
    }
    return q;
}
uint32_t __umodsi3(uint32_t a, uint32_t b) { return a - __udivsi3(a, b) * b; }

static const uint32_t crc_nib[16] = {
    0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
    0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C,
};

static uint32_t crc32_update(uint32_t c, const uint8_t *p, uint32_t n)
{
    c = ~c;
    while (n--) { c ^= *p++; c = (c >> 4) ^ crc_nib[c & 15]; c = (c >> 4) ^ crc_nib[c & 15]; }
    return ~c;
}

// ---- UART ----
static void uart_isr(void *arg)
{
    (void)arg;
    uint32_t st = REG(UART_INT_ST);
    if (st & (1u << 4)) rx_overflow = 1;                // hardware RX FIFO overflowed: a byte is lost
    while (REG(UART_STATUS) & 0xFF) {
        uint8_t b = (uint8_t)REG(UART_FIFO);
        if (ring_head - ring_tail >= RING_SIZE) { rx_overflow = 1; continue; }
        ring[ring_head & (RING_SIZE - 1)] = b;
        ring_head++;
    }
    REG(UART_INT_CLR) = st;
}

static inline int rx_byte(void)
{
    while (ring_head == ring_tail) { }
    uint8_t b = ring[ring_tail & (RING_SIZE - 1)];
    ring_tail++;
    return b;
}

static void tx_byte(uint8_t b)
{
    while (((REG(UART_STATUS) >> 16) & 0xFF) >= 120) { }
    REG(UART_FIFO) = b;
}

static void tx_slip(uint8_t b)
{
    if (b == 0xC0) { tx_byte(0xDB); tx_byte(0xDC); }
    else if (b == 0xDB) { tx_byte(0xDB); tx_byte(0xDD); }
    else tx_byte(b);
}

static void respond(uint8_t cmd, uint32_t val, uint8_t status, uint8_t err)
{
    uint8_t h[10] = { 1, cmd, 2, 0, (uint8_t)val, (uint8_t)(val >> 8), (uint8_t)(val >> 16), (uint8_t)(val >> 24), status, err };
    tx_byte(0xC0);
    for (int i = 0; i < 10; ++i) tx_slip(h[i]);
    tx_byte(0xC0);
}

static void respond_data(uint8_t cmd, const uint8_t *d, uint32_t n)
{
    uint8_t h[8] = { 1, cmd, (uint8_t)(n + 2), (uint8_t)((n + 2) >> 8), 0, 0, 0, 0 };
    tx_byte(0xC0);
    for (int i = 0; i < 8; ++i) tx_slip(h[i]);
    for (uint32_t i = 0; i < n; ++i) tx_slip(d[i]);
    tx_slip(0); tx_slip(0);
    tx_byte(0xC0);
}

// Returns the length of the next SLIP frame in pkt[], or -1 for an oversized one.
static int read_frame(void)
{
    int b;
    do { b = rx_byte(); } while (b != 0xC0);
    uint32_t n = 0;
    int bad = 0;
    for (;;) {
        b = rx_byte();
        if (b == 0xC0) { if (n == 0 && !bad) continue; break; }
        if (b == 0xDB) { b = rx_byte(); b = (b == 0xDC) ? 0xC0 : (b == 0xDD) ? 0xDB : b; }
        if (n < PKT_MAX) pkt[n++] = (uint8_t)b; else bad = 1;
    }
    return bad ? -1 : (int)n;
}

// ---- flash ----
static void spi_run(uint32_t cmd) { REG(SPI_CMD) = cmd; while (REG(SPI_CMD) & 0x7FFFFFFFu) { } }

// Waits for the write-in-progress bit to clear.  Returns 0, or -1 when the chip is still busy after `us`.
static int flash_wait_idle(uint32_t us)
{
    for (uint32_t t = 0; ; t += 20) {
        spi_run(SPI_CMD_RDSR);
        if (!(REG(SPI_STATUS) & 1)) return 0;
        if (t >= us) return -1;
        ets_delay_us(20);
    }
}

static int flash_erase(uint32_t addr, int block)
{
    if (flash_wait_idle(T_BLOCK_US)) return -1;      // generous: the previous sector may still be finishing
    spi_run(SPI_CMD_WREN);
    REG(SPI_ADDR) = addr & 0xFFFFFFu;
    spi_run(block ? SPI_CMD_BE : SPI_CMD_SE);
    return flash_wait_idle(block ? T_BLOCK_US : T_SECTOR_US);
}

// Programs up to one page (len a multiple of 4, not crossing a page boundary), 64 bytes per command.
static int flash_program(uint32_t addr, const uint8_t *src, uint32_t len)
{
    while (len) {
        uint32_t n = len > 64 ? 64 : len;
        if (flash_wait_idle(T_SECTOR_US)) return -1;
        for (uint32_t i = 0; i < n; i += 4) REG(SPI_W0 + i) = *(const uint32_t *)(src + i);
        spi_run(SPI_CMD_WREN);
        REG(SPI_ADDR) = (addr & 0xFFFFFFu) | (n << 24);
        spi_run(SPI_CMD_PP);
        if (flash_wait_idle(T_PAGE_US)) return -1;
        addr += n; src += n; len -= n;
    }
    return 0;
}
// Writes one output sector.  Returns 0, or an error code for a sector that could not be written or read back.
static int write_sector(uint32_t addr, const uint8_t *src, uint32_t n4)
{
    int need_erase = 0;
    if (addr < job.erased_end) {                 // inside a 64 KiB block that was just erased
        for (uint32_t i = 0; i < n4; ++i) cmp[i] = 0xFF;
    } else {
        if (SPIRead(addr, cmp, n4) != 0) return ERR_FLASH_WRITE;
        int same = 1;
        for (uint32_t i = 0; i < n4; i += 4) {
            uint32_t o = *(uint32_t *)(cmp + i), w = *(uint32_t *)(src + i);
            if (o != w) { same = 0; if ((o & w) != w) { need_erase = 1; break; } }
        }
        if (same) return 0;
    }
    if (need_erase) {
        // A 64 KiB block erase is about 3x faster than 16 sector erases, so use it whenever a whole
        // aligned block will be overwritten anyway.  If it fails, retry sector by sector to find the bad one.
        int done = 0;
        if (!(addr & (BLOCK - 1)) && job.base + job.out_size - addr >= BLOCK) {
            if (flash_erase(addr, 1) == 0) { job.erased_end = addr + BLOCK; done = 1; }
        }
        if (!done && flash_erase(addr, 0) != 0) return ERR_FLASH_WRITE;
        for (uint32_t i = 0; i < n4; ++i) cmp[i] = 0xFF;
    }
    for (uint32_t off = 0; off < n4; off += PAGE) {
        uint32_t len = n4 - off < PAGE ? n4 - off : PAGE;
        int diff = 0;
        for (uint32_t i = 0; i < len; i += 4)
            if (*(uint32_t *)(cmp + off + i) != *(uint32_t *)(src + off + i)) { diff = 1; break; }
        if (diff && flash_program(addr + off, src + off, len) != 0) return ERR_FLASH_WRITE;
    }
    if (SPIRead(addr, cmp, n4) != 0) return ERR_FLASH_WRITE;     // read back: a sector can accept the commands and still not hold the data
    for (uint32_t i = 0; i < n4; i += 4)
        if (*(uint32_t *)(cmp + i) != *(uint32_t *)(src + i)) return ERR_FLASH_WRITE;
    return 0;
}

static int flush_sector(void)
{
    uint32_t n = job.out_size - job.flushed;
    if (n > SECTOR) n = SECTOR;
    uint32_t addr = job.base + job.flushed;
    uint8_t *src = dict + (job.flushed & (DICT_SIZE - 1));
    uint32_t n4 = (n + 3) & ~3u;
    for (uint32_t i = n; i < n4; ++i) src[i] = 0xFF;
    job.crc = crc32_update(job.crc, src, n);
    job.flushed += n;
    for (uint32_t i = 0; i < nskip; ++i)
        if (skip_list[i] == addr) return 0;      // the user asked for this sector to stay untouched
    int e = write_sector(addr, src, n4);
    if (e && job.tolerant) {
        if (job.nbad >= MAX_BAD) return ERR_TOO_MANY_BAD;
        job.bad[job.nbad++] = addr;
        job.erased_end = 0;
        return 0;                                 // carry on with the next sector
    }
    return e;
}

// Decodes everything that is safely available.  `final` is set once every stream byte has arrived.
static int decode(int final)
{
    if (!job.started) {
        if (job.in_have < 5) return 0;
        if (lzma_start(&dec, inbuf) != 0) return ERR_DECODE;
        job.in_pos = 5; job.started = 1;
    }
    while (dec.pos < job.out_size && (final || job.in_have - job.in_pos >= LZMA_NEED_IN)) {
        const uint8_t *np = lzma_step(&dec, inbuf + job.in_pos, 0);
        if (!np) return ERR_DECODE;
        job.in_pos = (uint32_t)(np - inbuf);
        if (job.in_pos > job.in_have) return ERR_TRUNCATED;
        if (dec.pos > job.out_size) return ERR_DECODE;
        while (dec.pos - job.flushed >= SECTOR) { int e = flush_sector(); if (e) return e; }
    }
    if (dec.pos >= job.out_size) {
        while (job.flushed < job.out_size) { int e = flush_sector(); if (e) return e; }
    }
    // keep the unread tail for the next block
    uint32_t keep = job.in_have - job.in_pos;
    for (uint32_t i = 0; i < keep; ++i) inbuf[i] = inbuf[job.in_pos + i];
    job.in_have = keep; job.in_pos = 0;
    return 0;
}

static uint32_t le32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static void cmd_begin(const uint8_t *d, uint32_t len)
{
    if (len < 16) { respond(CMD_XZ_BEGIN, 0, 1, ERR_BAD_PARAM); return; }
    uint32_t off = le32(d), out = le32(d + 4), in = le32(d + 8), pd = le32(d + 12);
    uint8_t props = (uint8_t)pd; uint32_t dlog = (pd >> 8) & 0xFF;
    if ((off & (SECTOR - 1)) || out == 0 || in < 5 || off + out > 0x1000000u || (1u << dlog) != DICT_SIZE) {
        respond(CMD_XZ_BEGIN, 0, 1, ERR_BAD_PARAM); return;
    }
    if (lzma_init(&dec, props, dict, DICT_SIZE, probs) != 0) { respond(CMD_XZ_BEGIN, 0, 1, ERR_BAD_PARAM); return; }
    SPIUnlock();
    job.tolerant = len >= 20 && (le32(d + 16) & 1);
    job.nbad = 0;
    job.active = 1; job.started = 0; job.base = off; job.out_size = out; job.in_size = in;
    job.in_got = 0; job.seq = 0; job.in_pos = job.in_have = 0; job.flushed = 0; job.crc = 0; job.error = 0; job.erased_end = 0;
    respond(CMD_XZ_BEGIN, 0, 0, 0);
}

static void cmd_data(const uint8_t *d, uint32_t len, uint32_t chk)
{
    if (!job.active || job.error) { respond(CMD_XZ_DATA, 0, 1, job.error ? job.error : ERR_STATE); return; }
    if (len < 4 || len - 4 > BLOCK_MAX) { respond(CMD_XZ_DATA, 0, 1, ERR_BAD_PARAM); return; }
    uint32_t n = len - 4, seq = le32(d);
    uint32_t c = 0xEF;
    for (uint32_t i = 0; i < n; ++i) c ^= d[4 + i];
    if (c != (chk & 0xFF)) { respond(CMD_XZ_DATA, 0, 1, ERR_CHECKSUM); return; }
    if (rx_overflow) { job.error = ERR_OVERFLOW; respond(CMD_XZ_DATA, 0, 1, ERR_OVERFLOW); return; }
    if (seq != job.seq) { respond(CMD_XZ_DATA, 0, 1, ERR_SEQ); return; }
    if (job.in_got + n > job.in_size) { job.error = ERR_BAD_PARAM; respond(CMD_XZ_DATA, 0, 1, ERR_BAD_PARAM); return; }
    for (uint32_t i = 0; i < n; ++i) inbuf[job.in_have + i] = d[4 + i];
    job.in_have += n; job.in_got += n; job.seq++;
    respond(CMD_XZ_DATA, 0, 0, 0);          // acknowledge now; the host sends the next block while we decode
    int final = job.in_got == job.in_size;
    if (final) for (uint32_t i = 0; i < LZMA_NEED_IN; ++i) inbuf[job.in_have + i] = 0;
    int e = decode(final);
    if (e) job.error = e;
}

static void cmd_end(void)
{
    if (!job.active) { respond(CMD_XZ_END, 0, 1, ERR_STATE); return; }
    if (job.error) { respond(CMD_XZ_END, 0, 1, job.error); return; }
    if (job.in_got != job.in_size || job.flushed != job.out_size) { respond(CMD_XZ_END, 0, 1, ERR_TRUNCATED); return; }
    job.active = 0;
    respond(CMD_XZ_END, job.crc, 0, 0);
}

static void cmd_baud(const uint8_t *d, uint32_t len)
{
    if (len < 8) { respond(CMD_CHANGE_BAUD, 0, 1, ERR_BAD_PARAM); return; }
    uint32_t nb = le32(d), ob = le32(d + 4);
    respond(CMD_CHANGE_BAUD, 0, 0, 0);
    ets_delay_us(10000);
    uint32_t div = REG(UART_CLKDIV) & 0xFFFFF;
    uint32_t clk = div * ob;                     // UART clock in Hz, derived from the current setting
    uart_div_modify(0, clk / nb);
    ets_delay_us(1000);
}

__attribute__((section(".text.entry"), noreturn)) void stub_main(void)
{
    for (uint32_t *p = &_bss_start; p < &_bss_end; ++p) *p = 0;
    SelectSpiFunction();
    spi_flash_attach();
    REG(UART_CONF1) = 16 | (2u << 24) | (1u << 31);   // RX full at 16 bytes, timeout after 2 idle chars
    ets_isr_attach(5, uart_isr, 0);
    REG(UART_INT_ENA) |= 0x101;
    ets_isr_unmask(1u << 5);

    tx_byte(0xC0); tx_byte('O'); tx_byte('H'); tx_byte('A'); tx_byte('I'); tx_byte(0xC0);

    for (;;) {
        int n = read_frame();
        if (n < 8 || pkt[0] != 0) continue;
        uint8_t cmd = pkt[1];
        uint32_t len = pkt[2] | (pkt[3] << 8), chk = le32(pkt + 4);
        if (len > (uint32_t)n - 8) continue;
        const uint8_t *d = pkt + 8;
        switch (cmd) {
        case CMD_XZ_BEGIN:    cmd_begin(d, len); break;
        case CMD_XZ_DATA:     cmd_data(d, len, chk); break;
        case CMD_XZ_END:      cmd_end(); break;
        case CMD_XZ_BADLIST: {
            uint8_t b[4 + 4 * MAX_BAD];
            uint32_t c = (uint32_t)job.nbad;
            for (int k = 0; k < 4; ++k) b[k] = (uint8_t)(c >> (8 * k));
            for (uint32_t i = 0; i < c; ++i) for (int k = 0; k < 4; ++k) b[4 + 4 * i + k] = (uint8_t)(job.bad[i] >> (8 * k));
            respond_data(cmd, b, 4 + 4 * c);
            break;
        }
        case CMD_XZ_SKIP:
            nskip = 0;
            for (uint32_t i = 0; i + 4 <= len && nskip < MAX_SKIP; i += 4) skip_list[nskip++] = le32(d + i);
            respond(cmd, nskip, 0, 0);
            break;
        case CMD_CHANGE_BAUD: cmd_baud(d, len); break;
        case CMD_READ_REG:    respond(cmd, len >= 4 ? REG(le32(d)) : 0, 0, 0); break;
        case CMD_SET_PARAMS:
            if (len >= 24) SPIParamCfg(0, le32(d + 4), le32(d + 8), le32(d + 12), le32(d + 16), le32(d + 20));
            respond(cmd, 0, 0, 0); break;
        case CMD_FLASH_END:   respond(cmd, 0, 0, 0); break;
        default:              respond(cmd, 0, 1, ERR_INVALID_CMD); break;
        }
    }
}

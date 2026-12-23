// HWTEST22: 1 MiB destructive, manually armed probe of the flash paths HWTEST18-21 did not cover:
// the ROM 64 KB block erase, and direct SPI0 commands (sector erase, block erase, 64-byte page program)
// timed until the flash status register drops WIP. No status-register write and no chip erase.
#include <stdint.h>

#define REG(a) (*(volatile uint32_t *)(a))
#define GPIO_SET 0x60000304u
#define GPIO_CLR 0x60000308u
#define GPIO_EN_SET 0x60000310u
#define GPIO_EN_CLR 0x60000314u
#define GPIO_IN 0x60000318u
#define UART0 0x60000000u
#define SPI0 0x60000200u
#define IOMUX(off) (0x60000800u + (off))
#define WDT_CTL 0x60000900u
#define DPORT_CLKCTL 0x3ff00014u
#define MARK 4u
#define PHASE 5u
#define ARM 12u
#define OTA_BEGIN 0x100000u
#define OTA_END 0x200000u
#define SECTOR 4096u
#define PAGE 256u
#ifndef MHZ
#define MHZ 160u
#endif
#if MHZ != 80 && MHZ != 160
#error "Use a non-overclocked 80 or 160 MHz CPU"
#endif
#define SECTORS ((OTA_END - OTA_BEGIN) / SECTOR)
#define PAGES (SECTORS * (SECTOR / PAGE))
_Static_assert(OTA_BEGIN % SECTOR == 0 && OTA_END % SECTOR == 0 && SECTORS == 256u, "1 MiB OTA range");

extern void rom_i2c_writeReg(uint8_t block, uint8_t host, uint8_t reg, uint8_t data);
extern void Cache_Read_Disable(void);
extern int SPIRead(uint32_t addr, void *dst, uint32_t size);
extern int SPIWrite(uint32_t addr, const void *src, uint32_t size);
extern int SPIEraseSector(uint32_t sector);
extern int SPIEraseBlock(uint32_t block);

static inline uint32_t ccount(void) { uint32_t c; __asm__ volatile("rsr %0, ccount" : "=a"(c)); return c; }
static inline void sync_bus(void) { __asm__ volatile("memw" ::: "memory"); }
static inline void high(unsigned pin) { REG(GPIO_SET) = 1u << pin; sync_bus(); }
static inline void low(unsigned pin) { REG(GPIO_CLR) = 1u << pin; sync_bus(); }
static void delay_us(uint32_t us) {
    uint32_t start = ccount(), ticks = us * MHZ;
    while ((uint32_t)(ccount() - start) < ticks) {}
}
static void delay_ms(uint32_t ms) { while (ms--) delay_us(1000); }

static void putc0(char c) {
    while (((REG(UART0 + 0x1c) >> 16) & 255u) > 100u) {}
    REG(UART0) = (uint8_t)c;
}
static void puts0(const char *p) { while (*p) putc0(*p++); }
static void hex(uint32_t n) {
    for (int i = 28; i >= 0; i -= 4) {
        unsigned v = (n >> i) & 15u;
        putc0((char)(v < 10 ? '0' + v : 'A' + v - 10));
    }
}
static void dec(uint32_t n) {
    static const uint32_t powers[] = {1000000000u, 100000000u, 10000000u, 1000000u,
        100000u, 10000u, 1000u, 100u, 10u, 1u};
    unsigned started = 0;
    for (unsigned i = 0; i < sizeof powers / sizeof powers[0]; ++i) {
        unsigned digit = 0;
        while (n >= powers[i]) { n -= powers[i]; ++digit; }
        if (digit || started || powers[i] == 1) { putc0((char)('0' + digit)); started = 1; }
    }
}
static void field(const char *name, uint32_t n) { puts0(name); dec(n); }
static void newline(void) { puts0("\r\n"); }

static void __attribute__((noreturn)) stop_error(const char *why, uint32_t address, uint32_t detail) {
    low(MARK); low(PHASE);
    puts0("FAIL "); puts0(why); puts0(" addr=0x"); hex(address);
    puts0(" detail=0x"); hex(detail); newline();
    // Steady high/high is a visible failure indicator; never retry or erase again.
    high(PHASE); high(MARK);
    for (;;) __asm__ volatile("nop");
}
static uint32_t read_jedec(void) {
    // ESP8266 SPI0 built-in RDID command (0x9f). Density byte 0x16 = 4 MiB.
    REG(SPI0) = 1u << 28;
    uint32_t start = ccount();
    while (REG(SPI0) & (1u << 28)) {
        if ((uint32_t)(ccount() - start) > MHZ * 100000u) stop_error("RDID timeout", 0, 0);
    }
    return REG(SPI0 + 0x40) & 0xffffffu;
}
static void arm_once(void) {
    // Require a fresh release -> press -> release after boot, not a held boot strap.
    while (!(REG(GPIO_IN) & (1u << ARM))) {}
    delay_ms(30);
    for (;;) {
        while (REG(GPIO_IN) & (1u << ARM)) {}
        delay_ms(30);
        if (!(REG(GPIO_IN) & (1u << ARM))) break;
    }
    while (!(REG(GPIO_IN) & (1u << ARM))) {}
    delay_ms(30);
}



#define BLOCK 65536u
#define BLOCKS ((OTA_END - OTA_BEGIN) / BLOCK)
static uint32_t page[PAGE / 4], readback[PAGE / 4];

// Record: cmd = cycles until the command register clears (0 for ROM calls),
// busy = cycles from issue until the call returned / WIP cleared.
struct rec { uint32_t cmd, busy; uint16_t idx; uint8_t phase, pass, k, state; };
#define N0 60u
#define N1 12u
#define N2 96u
#define N3 16u
#define N4 64u
#define RECS (N0 + N1 + N2 + N3 + N4)
static struct rec recs[RECS];
static uint32_t nrec;

static void check_range(uint32_t addr, uint32_t size) {
    if (addr < OTA_BEGIN || addr + size > OTA_END) stop_error("range", addr, size);
}
static void program_fill(uint32_t addr, uint32_t size, uint32_t word) {
    check_range(addr, size);
    for (uint32_t j = 0; j < PAGE / 4; ++j) page[j] = word;
    for (uint32_t a = addr; a < addr + size; a += PAGE) {
        int rc = SPIWrite(a, page, PAGE);
        if (rc) stop_error("program", a, (uint32_t)rc);
        delay_us(20);
    }
}
static void verify_fill(uint32_t addr, uint32_t size, uint32_t word, const char *why) {
    check_range(addr, size);
    for (uint32_t a = addr; a < addr + size; a += PAGE) {
        int rc = SPIRead(a, readback, PAGE);
        if (rc) stop_error(why, a, (uint32_t)rc);
        for (uint32_t j = 0; j < PAGE / 4; ++j)
            if (readback[j] != word) stop_error(why, a + j * 4u, readback[j]);
    }
}
static struct rec *new_rec(uint32_t phase, uint32_t pass, uint32_t k, uint32_t state, uint32_t idx) {
    if (nrec >= RECS) stop_error("too many records", nrec, RECS);
    struct rec *r = &recs[nrec++];
    r->cmd = 0; r->busy = 0; r->idx = (uint16_t)idx;
    r->phase = (uint8_t)phase; r->pass = (uint8_t)pass; r->k = (uint8_t)k; r->state = (uint8_t)state;
    return r;
}

static void spi_cmd(uint32_t bit, uint32_t *cycles) {
    uint32_t start = ccount();
    REG(SPI0) = bit;
    while (REG(SPI0) & bit) {
        if ((uint32_t)(ccount() - start) > MHZ * 20000000u) stop_error("SPI0 command timeout", bit, 0);
    }
    if (cycles) *cycles = ccount() - start;
}
static uint32_t rdsr(void) { spi_cmd(1u << 27, 0); return REG(SPI0 + 0x10) & 0xffu; }
// WREN, then the command, then poll RDSR until WIP clears. Records cycles to command-done and to WIP-clear.
static void direct_op(struct rec *r, uint32_t bit, uint32_t addr_reg) {
    spi_cmd(1u << 30, 0);
    REG(SPI0 + 4) = addr_reg;
    uint32_t start = ccount();
    high(MARK);
    REG(SPI0) = bit;
    while (REG(SPI0) & bit) {
        if ((uint32_t)(ccount() - start) > MHZ * 20000000u) stop_error("SPI0 command timeout", bit, 0);
    }
    r->cmd = ccount() - start;
    while (rdsr() & 1u) {
        if ((uint32_t)(ccount() - start) > MHZ * 20000000u) stop_error("WIP never cleared", bit, 0);
    }
    r->busy = ccount() - start;
    low(MARK);
    delay_us(20);
}

static void rom_block_erase(struct rec *r, uint32_t block) {
    check_range(OTA_BEGIN + block * BLOCK, BLOCK);
    high(MARK); uint32_t start = ccount();
    int rc = SPIEraseBlock(OTA_BEGIN / BLOCK + block);
    r->busy = ccount() - start; low(MARK);
    if (rc) stop_error("block erase", block, (uint32_t)rc);
    verify_fill(OTA_BEGIN + block * BLOCK, BLOCK, 0xffffffffu, "block erase verify");
    delay_us(20);
}
// States of a 64 KB block before the erase: 0 blank, 1 all 00, 2 all FE, 3 all AA, 4 only page 0 programmed.
static void block_state(uint32_t block, uint32_t state) {
    uint32_t base = OTA_BEGIN + block * BLOCK;
    if (state == 1) program_fill(base, BLOCK, 0x00000000u);
    else if (state == 2) program_fill(base, BLOCK, 0xfefefefeu);
    else if (state == 3) program_fill(base, BLOCK, 0xaaaaaaaau);
    else if (state == 4) program_fill(base, PAGE, 0x00000000u);
}

void __attribute__((noreturn, section(".entry"))) entry(void) {
    uint32_t old_ps;
    __asm__ volatile("rsil %0, 15" : "=a"(old_ps)); (void)old_ps;
    REG(WDT_CTL) &= ~1u;
    REG(DPORT_CLKCTL) &= ~1u;
    rom_i2c_writeReg(103, 4, 1, 0x88);
    rom_i2c_writeReg(103, 4, 2, 0x91);
#if MHZ == 160
    REG(DPORT_CLKCTL) |= 1u;
#endif
    REG(IOMUX(0x3c)) = 0; REG(IOMUX(0x40)) = 0;
    low(MARK); low(PHASE);
    REG(GPIO_EN_SET) = (1u << MARK) | (1u << PHASE);
    REG(GPIO_EN_CLR) = 1u << ARM;
    REG(IOMUX(0x04)) = (3u << 4) | 0x80u;
    REG(IOMUX(0x18)) = 0;
    REG(UART0 + 0x14) = 80000000u / 115200u;
    REG(UART0 + 0x20) = 0x1cu;
    REG(UART0 + 0x28) = 0;

    Cache_Read_Disable();
    uint32_t id = read_jedec();
    puts0("\r\nHWTEST22 BLOCK ERASE AND DIRECT COMMANDS\r\nJEDEC=0x"); hex(id);
    field(" CPU_MHz=", MHZ); newline();
    if ((id >> 16) != 0x16u || !(id & 0xffu) || (id & 0xffu) == 0xffu)
        stop_error("requires JEDEC 4 MiB flash", 0, id);
    puts0("ALL of 0x100000..0x1FFFFF WILL BE ERASED REPEATEDLY. No status write, no chip erase.\r\n");
    puts0("Arm: momentarily connect GPIO12 to GND then release. No automatic repeat.\r\n");
    arm_once();
    puts0("START in 500 ms; expect under 1 minute\r\n"); delay_ms(500);
    high(PHASE); delay_us(1000); low(PHASE); delay_ms(10);

    // This image has no C runtime: .bss is NOT zeroed on real hardware. Initialise every counter explicitly.
    nrec = 0;
    for (uint32_t s = 0; s < SECTORS; ++s) {
        int rc = SPIEraseSector(OTA_BEGIN / SECTOR + s);
        if (rc) stop_error("initial erase", OTA_BEGIN + s * SECTOR, (uint32_t)rc);
    }
    verify_fill(OTA_BEGIN, OTA_END - OTA_BEGIN, 0xffffffffu, "initial blank");
    delay_ms(100);

    // P0: ROM SPIEraseBlock by start state: 3 passes x 5 states x 4 blocks.
    high(PHASE);
    for (uint32_t pass = 0; pass < 3; ++pass)
        for (uint32_t state = 0; state < 5; ++state)
            for (uint32_t j = 0; j < 4; ++j) {
                uint32_t block = (state * 4u + j) % BLOCKS;
                block_state(block, state);
                rom_block_erase(new_rec(0, pass, state * 4u + j, state, block), block);
            }
    low(PHASE); delay_ms(100); high(PHASE);
    // P1: the same block, 12 program(00) / erase cycles.
    for (uint32_t c = 0; c < N1; ++c) {
        block_state(5, 1);
        rom_block_erase(new_rec(1, 0, c, 1, 5), 5);
    }
    low(PHASE); delay_ms(100); high(PHASE);
    // P2: direct sector erase (0x20): 3 passes x 32 sectors, the first 16 blank, the last 16 fully 00.
    for (uint32_t pass = 0; pass < 3; ++pass)
        for (uint32_t j = 0; j < 32; ++j) {
            uint32_t s = 32u + ((pass * 32u + j) % 64u);   // sectors 32..95, inside blocks 2..5
            uint32_t addr = OTA_BEGIN + s * SECTOR;
            uint32_t state = j >= 16u;
            if (state) program_fill(addr, SECTOR, 0u);
            struct rec *r = new_rec(2, pass, j, state, s);
            direct_op(r, 1u << 24, addr);
            verify_fill(addr, SECTOR, 0xffffffffu, "direct SE verify");
        }
    low(PHASE); delay_ms(100); high(PHASE);
    // P3: direct block erase (0xd8): 2 passes x 8 blocks, the first 4 blank, the last 4 fully 00.
    for (uint32_t pass = 0; pass < 2; ++pass)
        for (uint32_t j = 0; j < 8; ++j) {
            uint32_t block = 8u + j;
            uint32_t addr = OTA_BEGIN + block * BLOCK;
            uint32_t state = j >= 4u;
            if (state) program_fill(addr, BLOCK, 0u);
            struct rec *r = new_rec(3, pass, j, state, block);
            direct_op(r, 1u << 23, addr);
            verify_fill(addr, BLOCK, 0xffffffffu, "direct BE verify");
        }
    low(PHASE); delay_ms(100); high(PHASE);
    // P4: direct page program (0x02), 64 bytes from W0..W15, on blank pages. State = data pattern:
    // 0 all FF, 1 all 00, 2 all 55, 3 pseudo-random.
    uint32_t seed = 0x12345678u;
    for (uint32_t j = 0; j < N4; ++j) {
        uint32_t state = j & 3u;
        uint32_t addr = OTA_BEGIN + 14u * BLOCK + j * PAGE;       // block 14: blank after P0
        uint32_t w[16];
        for (unsigned i = 0; i < 16; ++i) {
            seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
            w[i] = state == 0 ? 0xffffffffu : state == 1 ? 0u : state == 2 ? 0x55555555u : seed;
            REG(SPI0 + 0x40 + 4u * i) = w[i];
        }
        struct rec *r = new_rec(4, 0, j, state, j);
        direct_op(r, 1u << 25, addr | (64u << 24));
        int rc = SPIRead(addr, readback, 64);
        if (rc) stop_error("direct PP read", addr, (uint32_t)rc);
        for (unsigned i = 0; i < 16; ++i)
            if (readback[i] != w[i]) stop_error("direct PP verify", addr + 4u * i, readback[i]);
    }
    low(PHASE);
    // Leave the range blank.
    for (uint32_t s = 0; s < SECTORS; ++s) {
        int rc = SPIEraseSector(OTA_BEGIN / SECTOR + s);
        if (rc) stop_error("final erase", OTA_BEGIN + s * SECTOR, (uint32_t)rc);
    }

    if (nrec != RECS) stop_error("record count", nrec, RECS);
    puts0("RESULT B,phase,pass,k,state,index,cmd_cycles,busy_cycles\r\n");
    for (uint32_t i = 0; i < nrec; ++i) {
        const struct rec *r = &recs[i];
        puts0("B,"); dec(r->phase); putc0(','); dec(r->pass); putc0(','); dec(r->k); putc0(',');
        dec(r->state); putc0(','); dec(r->idx); putc0(','); dec(r->cmd); putc0(','); dec(r->busy); newline();
    }
    field("PASS: records=", nrec); puts0("; all phases verified.\r\n");
    for (;;) __asm__ volatile("nop");
}

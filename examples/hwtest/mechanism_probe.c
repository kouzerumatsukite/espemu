// HWTEST21: 1 MiB destructive, manually armed ROM erase-timing mechanism probe: same-sector repeats,
// ping-pong between sectors, programmed-page density, and many erase orders.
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


static uint32_t page[PAGE / 4], readback[PAGE / 4];

// Record layout, all erase timings in CPU cycles.
struct rec { uint32_t cycles, at; uint16_t sector; uint8_t phase, pass, k, pages; };
#define NA 3u
#define NB 2u
#define NCYC 72u
#define NC 3u
#define ND 9u
#define RECS (NA * NCYC + NB * 2u * NCYC + NC * SECTORS + ND * SECTORS)
static struct rec recs[RECS];
static uint32_t nrec;
static uint64_t base; static uint32_t last_c;

static const uint8_t dens[8] = {1, 2, 3, 4, 6, 8, 12, 16};
// Erase orders: s = f(k). 0 asc, 1 pairs swapped, 2 evens then odds, 3 stride 3, 4 stride 5,
// 5 stride 17, 6 stride 19, 7 stride 37, 8 column-major over 16x16.
static uint32_t order_sector(uint32_t order, uint32_t k) {
    switch (order) {
    case 0: return k;
    case 1: return k ^ 1u;
    case 2: return k < 128u ? 2u * k : 2u * (k - 128u) + 1u;
    case 3: return (k * 3u) & 255u;
    case 4: return (k * 5u) & 255u;
    case 5: return (k * 17u) & 255u;
    case 6: return (k * 19u) & 255u;
    case 7: return (k * 37u) & 255u;
    default: return ((k & 15u) << 4) | (k >> 4);
    }
}
static const uint8_t pairs_b[NB][2] = {{5, 6}, {5, 200}};
static const uint8_t sectors_a[NA] = {5, 100, 200};

static void program_pages(uint32_t s, uint32_t first, uint32_t count) {
    for (uint32_t j = 0; j < PAGE / 4; ++j) page[j] = 0;
    for (uint32_t i = first; i < first + count; ++i) {
        uint32_t addr = OTA_BEGIN + s * SECTOR + i * PAGE;
        int rc = SPIWrite(addr, page, PAGE);
        if (rc) stop_error("program", addr, (uint32_t)rc);
        delay_us(20);
    }
}
static void verify_sector(uint32_t s, uint32_t first, uint32_t count, const char *why) {
    for (uint32_t i = 0; i < 16u; ++i) {
        uint32_t addr = OTA_BEGIN + s * SECTOR + i * PAGE;
        uint32_t value = (i >= first && i < first + count) ? 0u : 0xffffffffu;
        int rc = SPIRead(addr, readback, PAGE);
        if (rc) stop_error(why, addr, (uint32_t)rc);
        for (uint32_t j = 0; j < PAGE / 4; ++j)
            if (readback[j] != value) stop_error(why, addr + j * 4u, readback[j]);
    }
}
static void erase_timed(uint32_t phase, uint32_t pass, uint32_t k, uint32_t s, uint32_t pages) {
    uint32_t addr = OTA_BEGIN + s * SECTOR, now = ccount();
    base += (uint32_t)(now - last_c); last_c = now;
    high(MARK); uint32_t start = ccount();
    int rc = SPIEraseSector(addr / SECTOR);
    uint32_t dt = ccount() - start; low(MARK);
    if (rc) stop_error("erase", addr, (uint32_t)rc);
    struct rec *r = &recs[nrec++];
    r->cycles = dt; r->at = (uint32_t)((base + (start - now)) >> 10);
    r->sector = (uint16_t)s; r->phase = (uint8_t)phase; r->pass = (uint8_t)pass; r->k = (uint8_t)k;
    r->pages = (uint8_t)pages;
    verify_sector(s, 0, 0, "erase verify");
    delay_us(20);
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
    puts0("\r\nHWTEST21 ERASE MECHANISM\r\nJEDEC=0x"); hex(id);
    field(" CPU_MHz=", MHZ); newline();
    if ((id >> 16) != 0x16u || !(id & 0xffu) || (id & 0xffu) == 0xffu)
        stop_error("requires JEDEC 4 MiB flash", 0, id);
    puts0("ALL of 0x100000..0x1FFFFF (256 sectors) WILL BE ERASED REPEATEDLY (about 15-20 times each).\r\n");
    puts0("Arm: momentarily connect GPIO12 to GND then release. No automatic repeat.\r\n");
    arm_once();
    puts0("START in 500 ms; expect about 4 minutes\r\n"); delay_ms(500);
    high(PHASE); delay_us(1000); low(PHASE); delay_ms(10);

    // This image has no C runtime: .bss is NOT zeroed on real hardware (the emulator
    // fills RAM with 0 unless --ram-fill is used). Initialise every counter explicitly.
    nrec = 0; base = 0; last_c = ccount();
    // Start from a blank range so every phase has a known initial state.
    for (uint32_t s = 0; s < SECTORS; ++s) {
        int rc = SPIEraseSector(OTA_BEGIN / SECTOR + s);
        if (rc) stop_error("initial erase", OTA_BEGIN + s * SECTOR, (uint32_t)rc);
    }
    for (uint32_t s = 0; s < SECTORS; ++s) verify_sector(s, 0, 0, "initial blank");
    delay_ms(100);

    // A: one sector, repeated program(00, 16 pages) / erase cycles.
    high(PHASE);
    for (uint32_t a = 0; a < NA; ++a)
        for (uint32_t c = 0; c < NCYC; ++c) {
            program_pages(sectors_a[a], 0, 16);
            verify_sector(sectors_a[a], 0, 16, "program verify");
            erase_timed(0, a, c, sectors_a[a], 16);
        }
    low(PHASE); delay_ms(100); high(PHASE);
    // B: two sectors alternate, both fully programmed before each erase.
    for (uint32_t b = 0; b < NB; ++b)
        for (uint32_t c = 0; c < NCYC; ++c)
            for (uint32_t w = 0; w < 2; ++w) {
                uint32_t s = pairs_b[b][w];
                program_pages(s, 0, 16);
                verify_sector(s, 0, 16, "program verify");
                erase_timed(1, b, c * 2 + w, s, 16);
            }
    low(PHASE); delay_ms(100); high(PHASE);
    // C: programmed-page density. Pass 0: first d pages, d = f(s); pass 1: last d pages; pass 2: other assignment.
    for (uint32_t pass = 0; pass < NC; ++pass) {
        for (uint32_t s = 0; s < SECTORS; ++s) {
            uint32_t d = dens[pass == 0 ? s & 7u : pass == 1 ? (s + 3u) & 7u : (s * 5u) & 7u];
            uint32_t first = pass == 1 ? 16u - d : 0u;
            program_pages(s, first, d);
            verify_sector(s, first, d, "program verify");
        }
        delay_ms(100);
        for (uint32_t s = 0; s < SECTORS; ++s) {
            uint32_t d = dens[pass == 0 ? s & 7u : pass == 1 ? (s + 3u) & 7u : (s * 5u) & 7u];
            erase_timed(2, pass, s, s, d);
        }
    }
    low(PHASE); delay_ms(100); high(PHASE);
    // D: all-00 start, nine different erase orders.
    for (uint32_t o = 0; o < ND; ++o) {
        for (uint32_t s = 0; s < SECTORS; ++s) {
            program_pages(s, 0, 16);
            verify_sector(s, 0, 16, "program verify");
        }
        delay_ms(100);
        for (uint32_t k = 0; k < SECTORS; ++k) erase_timed(3, o, k, order_sector(o, k), 16);
    }
    low(PHASE);

    if (nrec != RECS) stop_error("record count", nrec, RECS);
    puts0("RESULT E,phase,pass,k,sector,pages,cycles,start_cycles_div1024\r\n");
    for (uint32_t i = 0; i < nrec; ++i) {
        const struct rec *r = &recs[i];
        puts0("E,"); dec(r->phase); putc0(','); dec(r->pass); putc0(','); dec(r->k); putc0(',');
        dec(r->sector); putc0(','); dec(r->pages); putc0(','); dec(r->cycles); putc0(',');
        dec(r->at); newline();
    }
    field("PASS: erases=", nrec); puts0("; all phases verified.\r\n");
    for (;;) __asm__ volatile("nop");
}

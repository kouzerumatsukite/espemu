// hwtest18: destructive *opt-in* 1 MiB flash timing probe for the 4 MiB
// Minespclone NoSDK layout. All code runs in IRAM, buffers/data in DRAM.
// The only mutable flash range is [0x100000, 0x200000). A fresh GPIO12
// low/high arm sequence is required on EVERY boot; never repeats by itself.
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
#define SECTORS ((OTA_END - OTA_BEGIN) / SECTOR)
#define PAGES ((OTA_END - OTA_BEGIN) / PAGE)
#ifndef PATTERNS
#define PATTERNS 1
#endif
#if PATTERNS != 0 && PATTERNS != 1
#error "PATTERNS must be 0 or 1"
#endif
#ifndef MHZ
#define MHZ 160u
#endif
#if MHZ != 80 && MHZ != 160
#error "Use a non-overclocked 80 or 160 MHz CPU"
#endif
_Static_assert(OTA_BEGIN % SECTOR == 0 && OTA_END % SECTOR == 0, "aligned OTA range");
_Static_assert(SECTORS == 256 && PAGES == 4096, "exactly 1 MiB");

extern void rom_i2c_writeReg(uint8_t block, uint8_t host, uint8_t reg, uint8_t data);
extern void Cache_Read_Disable(void);
extern int SPIRead(uint32_t addr, void *dst, uint32_t size);
extern int SPIWrite(uint32_t addr, const void *src, uint32_t size);
extern int SPIEraseSector(uint32_t sector);

static uint32_t page[PAGE / 4], readback[PAGE / 4];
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

struct stats { uint32_t min, max; uint64_t total; };
static void add(struct stats *s, uint32_t dt) {
    if (dt < s->min) s->min = dt;
    if (dt > s->max) s->max = dt;
    s->total += dt;  // per-call deltas avoid CCOUNT wrap over a long erase phase
}
static void report(const char *name, const struct stats *s, uint32_t count, unsigned shift) {
    puts0(name); field(" count=", count);
    field(" min_cycles=", s->min); field(" mean_cycles=", (uint32_t)(s->total >> shift));
    field(" max_cycles=", s->max); newline();  // divide by CPU MHz for microseconds
}
static void __attribute__((noreturn)) stop_error(const char *why, uint32_t address, uint32_t detail) {
    low(MARK); low(PHASE);
    puts0("FAIL "); puts0(why); puts0(" addr=0x"); hex(address);
    puts0(" detail=0x"); hex(detail); newline();
    // Steady high/high is a visible failure indicator; never retry or erase again.
    high(PHASE); high(MARK);
    for (;;) __asm__ volatile("nop");
}
#if PATTERNS
// Rotate FF, FE, AA, 00 by one position in each successive erase sector.
// Each sector sees all four patterns four times; across the full 1 MiB each
// pattern occurs exactly 1024 times and occupies every page offset equally.
static unsigned pattern_index(uint32_t address) {
    uint32_t offset = address - OTA_BEGIN;
    return ((offset / PAGE) + (offset / SECTOR)) & 3u;
}
static const uint32_t fill_words[] = {0xffffffffu, 0xfefefefeu, 0xaaaaaaaau, 0x00000000u};
static const char *const labels[] = {"PROGRAM_FF", "PROGRAM_FE", "PROGRAM_AA", "PROGRAM_00"};
static uint32_t pattern(uint32_t address) { return fill_words[pattern_index(address)]; }
#else
static uint32_t pattern(uint32_t address) {
    // Address-dependent deterministic baseline to detect aliasing and corruption.
    return 0xa5a55a5au ^ ((address >> 2) * 0x9e3779b9u);
}
#endif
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

void __attribute__((noreturn, section(".entry"))) entry(void) {
    uint32_t old_ps;
    __asm__ volatile("rsil %0, 15" : "=a"(old_ps)); (void)old_ps;
    REG(WDT_CTL) &= ~1u;  // standalone bare metal, long blocking ROM erases; no SDK watchdog
    REG(DPORT_CLKCTL) &= ~1u;
    rom_i2c_writeReg(103, 4, 1, 0x88);
    rom_i2c_writeReg(103, 4, 2, 0x91);
#if MHZ == 160
    REG(DPORT_CLKCTL) |= 1u;
#endif
    REG(IOMUX(0x3c)) = 0; REG(IOMUX(0x40)) = 0; // GPIO4/5 function 0
    low(MARK); low(PHASE);
    REG(GPIO_EN_SET) = (1u << MARK) | (1u << PHASE);
    REG(GPIO_EN_CLR) = 1u << ARM;
    REG(IOMUX(0x04)) = (3u << 4) | 0x80u; // GPIO12 input, pull-up
    REG(IOMUX(0x18)) = 0;    // GPIO1 UART0 TX
    REG(UART0 + 0x14) = 80000000u / 115200u;
    REG(UART0 + 0x20) = 0x1cu; // 8N1
    REG(UART0 + 0x28) = 0;    // no flow control

    // No flash-mapped code is needed at all. This mirrors NoSDK ROM operations
    // with the instruction cache disabled and avoids unrelated flash traffic.
    Cache_Read_Disable();
    uint32_t id = read_jedec();
    puts0("\r\nHWTEST18 OTA FLASH LATENCY\r\nJEDEC=0x"); hex(id);
    field(" CPU_MHz=", MHZ); newline();
#if PATTERNS
    puts0("Pattern mode: FF,FE,AA,00 interleaved, rotated per sector\r\n");
#else
    puts0("Pattern mode: address-dependent baseline\r\n");
#endif
    if ((id >> 16) != 0x16u || !(id & 0xffu) || (id & 0xffu) == 0xffu)
        stop_error("requires JEDEC 4 MiB flash", 0, id);
    puts0("Range 0x100000..0x1FFFFF WILL BE ERASED AND OVERWRITTEN.\r\n");
    puts0("Arm: momentarily connect GPIO12 to GND then release. No automatic repeat.\r\n");
    arm_once();
    puts0("START in 500 ms\r\n"); delay_ms(500);

    // Reference pulse of 1 ms on GPIO5, 10 ms gap before erase phase.
    high(PHASE); delay_us(1000); low(PHASE); delay_ms(10);

    struct stats erase = {UINT32_MAX, 0, 0}, write = {UINT32_MAX, 0, 0};
    struct stats read = {UINT32_MAX, 0, 0};
#if PATTERNS
    static struct stats by_pattern[4] = {{UINT32_MAX, 0, 0}, {UINT32_MAX, 0, 0},
                                  {UINT32_MAX, 0, 0}, {UINT32_MAX, 0, 0}};
#endif
    high(PHASE); // GPIO5 high = erase phase; GPIO4 = duration of one ROM operation
    for (uint32_t addr = OTA_BEGIN; addr < OTA_END; addr += SECTOR) {
        high(MARK); uint32_t begin = ccount();
        int rc = SPIEraseSector(addr / SECTOR);
        uint32_t dt = ccount() - begin; low(MARK);
        if (rc) stop_error("erase", addr, (uint32_t)rc);
        add(&erase, dt);
        delay_us(20); // visible gap in a downsampled analyzer trace
    }
    low(PHASE); report("ERASE", &erase, SECTORS, 8); delay_ms(100);

    // Program one aligned 256-byte ROM request per page, exactly 4096 pages.
    // Even FF pages call SPIWrite explicitly; a real ROM may skip no-op data.
    // Probe the flash bus if distinguishing actual PP/WIP from API time.
    // GPIO5 stays low throughout the program phase.
    for (uint32_t addr = OTA_BEGIN; addr < OTA_END; addr += PAGE) {
        for (uint32_t i = 0; i < PAGE / 4; ++i) page[i] = pattern(addr + i * 4u);
        high(MARK); uint32_t begin = ccount();
        int rc = SPIWrite(addr, page, PAGE);
        uint32_t dt = ccount() - begin; low(MARK);
        if (rc) stop_error("program", addr, (uint32_t)rc);
        add(&write, dt);
#if PATTERNS
        add(&by_pattern[pattern_index(addr)], dt);
#endif
        delay_us(20);
    }
    report("PROGRAM", &write, PAGES, 12);
#if PATTERNS
    for (unsigned i = 0; i < 4; ++i) report(labels[i], &by_pattern[i], PAGES / 4, 10);
#endif
    delay_ms(100);

    // Verify every word of the full megabyte, measuring aligned 256-B reads.
    high(PHASE);
    for (uint32_t addr = OTA_BEGIN; addr < OTA_END; addr += PAGE) {
        high(MARK); uint32_t begin = ccount();
        int rc = SPIRead(addr, readback, PAGE);
        uint32_t dt = ccount() - begin; low(MARK);
        if (rc) stop_error("read", addr, (uint32_t)rc);
        for (uint32_t i = 0; i < PAGE / 4; ++i)
            if (readback[i] != pattern(addr + i * 4u))
                stop_error("verify", addr + i * 4u, readback[i]);
        add(&read, dt); delay_us(20);
    }
    low(PHASE); report("READ_VERIFY", &read, PAGES, 12);
    puts0("PASS: verified every byte in 1 MiB; test pattern retained.\r\n");
    delay_ms(100);
    for (int i = 0; i < 2; ++i) { high(PHASE); delay_ms(5); low(PHASE); delay_ms(5); }
    // Stop. The next manually armed boot can erase the now programmed range.
    for (;;) __asm__ volatile("nop");
}

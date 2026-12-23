// HWTEST19: 64 KiB destructive, manually armed ROM page-program experiment.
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
#define SECTORS 16u
#define PAGES (SECTORS * 16u)
#define SECTOR_STRIDE 17u
#ifndef MHZ
#define MHZ 160u
#endif
#if MHZ != 80 && MHZ != 160
#error "Use a non-overclocked 80 or 160 MHz CPU"
#endif
_Static_assert(OTA_BEGIN % SECTOR == 0 && OTA_END % SECTOR == 0, "aligned OTA range");
_Static_assert(SECTORS == 16 && PAGES == 256, "exactly 64 KiB");
_Static_assert((SECTORS - 1) * SECTOR_STRIDE * SECTOR + SECTOR == OTA_END - OTA_BEGIN,
               "last sampled sector ends at the OTA boundary");

extern void rom_i2c_writeReg(uint8_t block, uint8_t host, uint8_t reg, uint8_t data);
extern void Cache_Read_Disable(void);
extern int SPIRead(uint32_t addr, void *dst, uint32_t size);
extern int SPIWrite(uint32_t addr, const void *src, uint32_t size);
extern int SPIEraseSector(uint32_t sector);

static uint32_t page[PAGE / 4], readback[PAGE / 4];
static uint32_t page_address(uint32_t i) {
    return OTA_BEGIN + (i / 16u) * SECTOR_STRIDE * SECTOR + (i % 16u) * PAGE;
}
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
    puts0("\r\nHWTEST19 PROGRAM CONTROLS\r\nJEDEC=0x"); hex(id);
    field(" CPU_MHz=", MHZ); newline();
    if ((id >> 16) != 0x16u || !(id & 0xffu) || (id & 0xffu) == 0xffu)
        stop_error("requires JEDEC 4 MiB flash", 0, id);
    puts0("16 sectors at 0x100000 + index*0x11000 WILL BE ERASED 8 TIMES.\r\n");
    puts0("Arm: momentarily connect GPIO12 to GND then release. No automatic repeat.\r\n");
    arm_once();
    puts0("START in 500 ms\r\n"); delay_ms(500);
    high(PHASE); delay_us(1000); low(PHASE); delay_ms(10);

    // Two identical four-round assignments at each physical page: the first
    // programs in ascending order, the second in descending order.
    static const uint32_t words[4] = {0xffffffffu, 0xfefefefeu, 0xaaaaaaaau, 0};
    static uint32_t cycles[8][PAGES];
    for (uint32_t round = 0; round < 8; ++round) {
        for (uint32_t s = 0; s < SECTORS; ++s) {
            uint32_t addr = page_address(s * 16u);
            int rc = SPIEraseSector(addr / SECTOR);
            if (rc) stop_error("erase", addr, (uint32_t)rc);
        }
        // Verify every byte is FF before starting the timed program phase.
        for (uint32_t i = 0; i < PAGES; ++i) {
            uint32_t addr = page_address(i);
            int rc = SPIRead(addr, readback, PAGE);
            if (rc) stop_error("blank read", addr, (uint32_t)rc);
            for (uint32_t j = 0; j < PAGE / 4; ++j)
                if (readback[j] != 0xffffffffu) stop_error("blank verify", addr + j * 4u, readback[j]);
        }
        // Separate bursts even if the emulator runs the unmarked erases instantly.
        delay_ms(100); high(PHASE);
        for (uint32_t ordinal = 0; ordinal < PAGES; ++ordinal) {
            uint32_t i = round < 4 ? ordinal : PAGES - 1 - ordinal;
            uint32_t sector = i / 16u, pos = i % 16u;
            uint32_t value = words[(pos + sector + round) & 3u];
            uint32_t addr = page_address(i);
            for (uint32_t j = 0; j < PAGE / 4; ++j) page[j] = value;
            high(MARK); uint32_t start = ccount();
            int rc = SPIWrite(addr, page, PAGE);
            uint32_t dt = ccount() - start; low(MARK);
            if (rc) stop_error("program", addr, (uint32_t)rc);
            cycles[round][i] = dt;
            delay_us(20);
        }
        low(PHASE);
        // Each round is verified before its result can be overwritten.
        for (uint32_t i = 0; i < PAGES; ++i) {
            uint32_t addr = page_address(i);
            uint32_t value = words[((i % 16u) + (i / 16u) + round) & 3u];
            int rc = SPIRead(addr, readback, PAGE);
            if (rc) stop_error("read", addr, (uint32_t)rc);
            for (uint32_t j = 0; j < PAGE / 4; ++j)
                if (readback[j] != value) stop_error("verify", addr + j * 4u, readback[j]);
        }
    }
    // Emit results only after all timed calls: serial traffic cannot disturb them.
    puts0("RESULT round,sector,page,pattern,cycles\r\n");
    for (uint32_t round = 0; round < 8; ++round) {
        for (uint32_t i = 0; i < PAGES; ++i) {
            uint32_t sector = i / 16u, pos = i % 16u;
            puts0("P,"); dec(round); putc0(','); dec(sector); putc0(','); dec(pos); putc0(',');
            dec((pos + sector + round) & 3u); putc0(','); dec(cycles[round][i]); newline();
        }
    }
    puts0("PASS: 2048 writes; all rounds blank-checked and verified.\r\n");
    for (;;) __asm__ volatile("nop");
}

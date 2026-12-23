// HWTEST20: 1 MiB destructive, manually armed ROM erase-timing experiment (start state, order, delay),
// plus per-page program timing across the whole range for the 00/FE/AA patterns.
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
#define STEPS 10u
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

enum { ORD_ASC, ORD_DESC, ORD_STRIDE };
struct step { uint32_t word; uint8_t sparse; uint8_t order; uint16_t delay_ms; uint8_t record_prog; };
// word: pattern programmed over the whole range before the erase pass (0xffffffff: none, erase blank/unknown).
// Step 0 starts from whatever is in the flash (unknown); step 1 erases an already-blank range.
static const struct step steps[STEPS] = {
    {0xffffffffu, 0, ORD_ASC,    0,   0},  // 0 unknown start data
    {0xffffffffu, 0, ORD_ASC,    0,   0},  // 1 blank (just erased) start
    {0x00000000u, 0, ORD_ASC,    0,   1},  // 2 all-00, ascending (also times 256 B 00 programs everywhere)
    {0x00000000u, 0, ORD_ASC,    0,   0},  // 3 same again: reproducibility
    {0x00000000u, 0, ORD_DESC,   0,   0},  // 4 same state, descending order
    {0x00000000u, 0, ORD_STRIDE, 0,   0},  // 5 same state, permuted order (s*37 mod 256)
    {0x00000000u, 0, ORD_ASC,    200, 0},  // 6 same state, ascending, 200 ms idle before each erase
    {0xfefefefeu, 0, ORD_ASC,    0,   1},  // 7 all-FE (one zero bit per byte)
    {0xaaaaaaaau, 0, ORD_ASC,    0,   1},  // 8 all-AA
    {0x00000000u, 1, ORD_ASC,    0,   0},  // 9 sparse: only page 0 of each sector is 00
};
static uint32_t erase_dt[STEPS][SECTORS], erase_at[STEPS][SECTORS];
static uint16_t prog_dt[3][PAGES];  // cycles >> 2, only for steps with record_prog

static uint32_t sector_at(uint32_t order, uint32_t k) {
    if (order == ORD_DESC) return SECTORS - 1u - k;
    if (order == ORD_STRIDE) return (k * 37u) & (SECTORS - 1u);
    return k;
}
static void verify_all(uint32_t blank_or_word, int sparse, const char *why) {
    for (uint32_t i = 0; i < PAGES; ++i) {
        uint32_t addr = OTA_BEGIN + i * PAGE;
        uint32_t value = blank_or_word;
        if (sparse && (i % 16u) != 0u) value = 0xffffffffu;
        int rc = SPIRead(addr, readback, PAGE);
        if (rc) stop_error(why, addr, (uint32_t)rc);
        for (uint32_t j = 0; j < PAGE / 4; ++j)
            if (readback[j] != value) stop_error(why, addr + j * 4u, readback[j]);
    }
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

    Cache_Read_Disable();
    uint32_t id = read_jedec();
    puts0("\r\nHWTEST20 ERASE CONTROLS\r\nJEDEC=0x"); hex(id);
    field(" CPU_MHz=", MHZ); newline();
    if ((id >> 16) != 0x16u || !(id & 0xffu) || (id & 0xffu) == 0xffu)
        stop_error("requires JEDEC 4 MiB flash", 0, id);
    puts0("ALL of 0x100000..0x1FFFFF (256 sectors) WILL BE ERASED 10 TIMES.\r\n");
    puts0("Arm: momentarily connect GPIO12 to GND then release. No automatic repeat.\r\n");
    arm_once();
    puts0("START in 500 ms; expect about 3 minutes\r\n"); delay_ms(500);
    high(PHASE); delay_us(1000); low(PHASE); delay_ms(10);

    uint32_t t0 = ccount();   // erase_at is cycles>>10 since t0 (wraps after ~27 s: accumulate)
    uint64_t base = 0; uint32_t last = t0;
    uint32_t prog_slot = 0;
    for (uint32_t st = 0; st < STEPS; ++st) {
        const struct step *S = &steps[st];
        if (S->word != 0xffffffffu) {
            for (uint32_t j = 0; j < PAGE / 4; ++j) page[j] = S->word;
            uint32_t slot = S->record_prog ? prog_slot : 0xffu;
            high(PHASE);
            for (uint32_t i = 0; i < PAGES; ++i) {
                if (S->sparse && (i % 16u) != 0u) continue;
                uint32_t addr = OTA_BEGIN + i * PAGE;
                high(MARK); uint32_t start = ccount();
                int rc = SPIWrite(addr, page, PAGE);
                uint32_t dt = ccount() - start; low(MARK);
                if (rc) stop_error("program", addr, (uint32_t)rc);
                if (slot != 0xffu) prog_dt[slot][i] = (uint16_t)(dt >> 2);
                delay_us(20);
            }
            low(PHASE);
            if (S->record_prog) ++prog_slot;
            verify_all(S->word, S->sparse, "program verify");
        }
        delay_ms(100);
        high(PHASE);
        for (uint32_t k = 0; k < SECTORS; ++k) {
            uint32_t s = sector_at(S->order, k);
            uint32_t addr = OTA_BEGIN + s * SECTOR;
            if (S->delay_ms) delay_ms(S->delay_ms);
            uint32_t now = ccount();
            base += (uint32_t)(now - last); last = now;
            high(MARK); uint32_t start = ccount();
            int rc = SPIEraseSector(addr / SECTOR);
            uint32_t dt = ccount() - start; low(MARK);
            if (rc) stop_error("erase", addr, (uint32_t)rc);
            erase_dt[st][s] = dt;
            erase_at[st][s] = (uint32_t)((base + (start - now)) >> 10);
            delay_us(20);
        }
        low(PHASE);
        verify_all(0xffffffffu, 0, "erase verify");
    }
    // Results only after all timed calls.
    puts0("RESULT E,step,sector,order_index,cycles,start_cycles_div1024\r\n");
    for (uint32_t st = 0; st < STEPS; ++st) {
        for (uint32_t k = 0; k < SECTORS; ++k) {
            uint32_t s = sector_at(steps[st].order, k);
            puts0("E,"); dec(st); putc0(','); dec(s); putc0(','); dec(k); putc0(',');
            dec(erase_dt[st][s]); putc0(','); dec(erase_at[st][s]); newline();
        }
    }
    puts0("RESULT W,slot,pattern,page_index,cycles_div4\r\n");
    uint32_t slot = 0;
    for (uint32_t st = 0; st < STEPS; ++st) {
        if (!steps[st].record_prog) continue;
        for (uint32_t i = 0; i < PAGES; ++i) {
            puts0("W,"); dec(slot); putc0(','); dec(st); putc0(','); dec(i); putc0(',');
            dec(prog_dt[slot][i]); newline();
        }
        ++slot;
    }
    puts0("PASS: 2560 erases, 12288 timed writes; all passes verified.\r\n");
    for (;;) __asm__ volatile("nop");
}

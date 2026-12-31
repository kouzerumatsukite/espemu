// Loading ESP32 firmware without running the second-stage bootloader: the loader does what the
// ESP-IDF bootloader does for the app (copy RAM segments, program the flash MMU for the DROM/IROM
// segments, enable the cache) and starts the CPU at the image entry as if called by CALLX8.
//
// Inputs: a whole flash image (bootloader at 0x1000, partition table at 0x8000), an app image
// (starts with 0xE9, placed at 0x10000), or an ELF (segments placed in a 4 MiB flash image).
#include "esp32.h"
#include "x32_internal.h"
#include <stdlib.h>
#include <string.h>

typedef struct { uint32_t addr, size; char *name; } sym_t;
static sym_t *syms; static size_t nsyms;

static int cmp_sym(const void *a, const void *b)
{
    const sym_t *x = a, *y = b;
    return x->addr < y->addr ? -1 : x->addr > y->addr ? 1 : (int)y->size - (int)x->size;
}

const char *x32_sym_name(uint32_t addr, uint32_t *start)
{
    size_t lo = 0, hi = nsyms;
    while (lo < hi) { size_t m = (lo + hi) / 2; if (syms[m].addr <= addr) lo = m + 1; else hi = m; }
    if (!lo) return NULL;
    const sym_t *s = &syms[lo - 1];
    uint32_t lim = s->size ? s->addr + s->size : (lo < nsyms ? syms[lo].addr : s->addr + 0x1000);
    if (addr >= lim) return NULL;
    if (start) *start = s->addr;
    return s->name;
}

uint32_t x32_sym_addr(const char *name)
{
    for (size_t i = 0; i < nsyms; i++) if (!strcmp(syms[i].name, name)) return syms[i].addr;
    return 0;
}

static uint8_t *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n < 0) { fclose(f); return NULL; }
    uint8_t *b = malloc((size_t)n + 1);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    fclose(f);
    *len = (size_t)n;
    return b;
}

static uint32_t le32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static int is_flash_vaddr(uint32_t a) { return (a - X32_DROM_BASE < X32_DROM_SIZE) || (a >= X32_IROM_LO && a < X32_IROM_HI); }

static void map_range(uint32_t vaddr, uint32_t flash_off, uint32_t len)
{
    for (uint32_t v = vaddr & ~0xFFFFu; v < vaddr + len; v += 0x10000) {
        uint32_t idx = v - X32_DROM_BASE < X32_DROM_SIZE ? (v - X32_DROM_BASE) >> 16 : 64 + ((v - X32_IROM_BASE) >> 16);
        XE.mmu[idx] = (uint16_t)(((flash_off & ~0xFFFFu) + (v - (vaddr & ~0xFFFFu))) >> 16);
    }
}

static int load_ram(uint32_t addr, const uint8_t *src, uint32_t len, char *err, size_t el)
{
    uint8_t *p = x32_ram_ptr(addr, len);
    if (!p) { snprintf(err, el, "segment %08x+%u is outside ESP32 RAM", addr, len); return -1; }
    memcpy(p, src, len);
    return 0;
}

static void set_flash_mode(int mode, int speed)
{
    // Read command per mode, as the cache uses it: lines for address and data, dummy clocks (inferred).
    static const int al[4] = { 4, 1, 2, 1 }, dl[4] = { 4, 4, 2, 2 }, dm[4] = { 4, 8, 0, 8 };
    if (mode < 0 || mode > 3) mode = 2;
    XE.flash_addr_lines = al[mode]; XE.flash_lines = dl[mode]; XE.flash_dummy = dm[mode];
    if (!XE.flash_mhz) XE.flash_mhz = speed == 0xF ? 80 : speed == 1 ? 26 : speed == 2 ? 20 : 40;
}
int x32_flash_mode_override = -1;

// ESP32 app image at flash offset `off`: header (8), extended header (16), segments.
static int load_app(uint32_t off, char *err, size_t el)
{
    const uint8_t *h = XE.flash + off;
    if (off + 24 > XE.flash_size || h[0] != 0xE9) { snprintf(err, el, "no app image (0xE9) at flash offset 0x%x", off); return -1; }
    int nseg = h[1];
    set_flash_mode(x32_flash_mode_override >= 0 ? x32_flash_mode_override : h[2], h[3] & 0xF);
    XE.entry = le32(h + 4);
    uint16_t chip = le16(h + 12);
    if (chip != 0) { snprintf(err, el, "app image is for chip id %u, not the classic ESP32 (0)", chip); return -1; }
    uint32_t pos = off + 24;
    for (int i = 0; i < nseg; i++) {
        if (pos + 8 > XE.flash_size) { snprintf(err, el, "segment %d header past the end of flash", i); return -1; }
        uint32_t a = le32(XE.flash + pos), n = le32(XE.flash + pos + 4);
        pos += 8;
        if (pos + n > XE.flash_size) { snprintf(err, el, "segment %d (%08x, %u bytes) past the end of flash", i, a, n); return -1; }
        if (is_flash_vaddr(a)) {
            if (((a ^ pos) & 0xFFFF) != 0) x32_log("segment %08x at flash 0x%x is not 64 KiB aligned with its address", a, pos);
            map_range(a, pos, n);
            if (!x32_quiet) x32_log("map %08x..%08x <- flash 0x%06x", a, a + n, pos);
        } else if (!x32_ram_ptr(a, n)) {
            if (!x32_quiet) x32_log("skip segment %08x (%u bytes): not RAM or flash (padding)", a, n);
        } else {
            if (load_ram(a, XE.flash + pos, n, err, el)) return -1;
            if (!x32_quiet) x32_log("load %08x..%08x (%u bytes)", a, a + n, n);
        }
        pos += n;
    }
    return 0;
}

static int alloc_flash(uint32_t size)
{
    free(XE.flash);
    XE.flash = malloc(size);
    if (!XE.flash) return -1;
    memset(XE.flash, 0xFF, size);
    XE.flash_size = size;
    return 0;
}

static int load_elf(const uint8_t *b, size_t len, char *err, size_t el)
{
    if (len < 52 || b[4] != 1 || b[5] != 1 || le16(b + 18) != 94) { snprintf(err, el, "not a 32-bit little-endian Xtensa ELF"); return -1; }
    if (alloc_flash(4u << 20)) { snprintf(err, el, "out of memory"); return -1; }
    set_flash_mode(x32_flash_mode_override >= 0 ? x32_flash_mode_override : 2, 0);
    XE.entry = le32(b + 24);
    uint32_t phoff = le32(b + 28); uint16_t phent = le16(b + 42), phnum = le16(b + 44);
    uint32_t next = 0x10000;   // where the next flash segment goes, keeping (vaddr - offset) 64 KiB aligned like elf2image
    for (int i = 0; i < phnum; i++) {
        const uint8_t *ph = b + phoff + (size_t)i * phent;
        if ((size_t)(ph - b) + 32 > len || le32(ph) != 1) continue;          // PT_LOAD
        uint32_t off = le32(ph + 4), va = le32(ph + 8), fsz = le32(ph + 16);
        if (!fsz || off + fsz > len) continue;
        if (is_flash_vaddr(va)) {
            uint32_t fo = (next & ~0xFFFFu) | (va & 0xFFFF);
            if (fo < next) fo += 0x10000;
            if (fo + fsz > XE.flash_size) { snprintf(err, el, "flash segment %08x does not fit in 4 MiB", va); return -1; }
            memcpy(XE.flash + fo, b + off, fsz);
            map_range(va, fo, fsz);
            next = fo + fsz;
            if (!x32_quiet) x32_log("map %08x..%08x <- flash 0x%06x (ELF)", va, va + fsz, fo);
        } else if (x32_ram_ptr(va, fsz)) {
            memcpy(x32_ram_ptr(va, fsz), b + off, fsz);
            if (!x32_quiet) x32_log("load %08x..%08x (%u bytes, ELF)", va, va + fsz, fsz);
        }
    }
    return 0;
}

int x32_load_symbols(const char *path)
{
    size_t len; uint8_t *b = slurp(path, &len);
    if (!b) return -1;
    if (len < 52 || memcmp(b, "\x7f" "ELF", 4)) { free(b); return -1; }
    uint32_t shoff = le32(b + 32); uint16_t shent = le16(b + 46), shnum = le16(b + 48);
    for (int i = 0; i < shnum; i++) {
        const uint8_t *sh = b + shoff + (size_t)i * shent;
        if ((size_t)(sh - b) + 40 > len || le32(sh + 4) != 2) continue;      // SHT_SYMTAB
        uint32_t off = le32(sh + 16), size = le32(sh + 20), link = le32(sh + 24), es = le32(sh + 36);
        const uint8_t *strh = b + shoff + (size_t)link * shent;
        uint32_t stroff = le32(strh + 16);
        if (!es) es = 16;
        for (uint32_t k = 0; k + es <= size && off + k + es <= len; k += es) {
            const uint8_t *e = b + off + k;
            uint32_t name = le32(e), val = le32(e + 4), sz = le32(e + 8);
            uint8_t info = e[12];
            if ((info & 15) != 2 || !val) continue;                           // STT_FUNC
            const char *nm = (const char *)b + stroff + name;
            syms = realloc(syms, (nsyms + 1) * sizeof *syms);
            syms[nsyms].addr = val; syms[nsyms].size = sz; syms[nsyms].name = strdup(nm);
            nsyms++;
        }
    }
    free(b);
    qsort(syms, nsyms, sizeof *syms, cmp_sym);
    return (int)nsyms;
}

int x32_load_image(const char *path, char *err, size_t el)
{
    size_t len; uint8_t *b = slurp(path, &len);
    if (!b) { snprintf(err, el, "cannot read %s", path); return -1; }
    int rc;
    if (len >= 4 && !memcmp(b, "\x7f" "ELF", 4)) {
        rc = load_elf(b, len, err, el);
        if (!rc && !nsyms) x32_load_symbols(path);
    } else {
        uint32_t size = 4u << 20;
        while (size < len) size <<= 1;
        if (alloc_flash(size)) { free(b); snprintf(err, el, "out of memory"); return -1; }
        uint32_t app = 0x10000;
        // Whole-flash image with the app straight at 0x1000 (esptool write_flash 0x0, no bootloader, no partition table):
        // the ROM bootloader loads it itself and the CPU is still on the 40 MHz crystal.
        if (b[0] != 0xE9 && len >= 0x1018 && b[0x1000] == 0xE9 && !(len >= 0x8002 && b[0x8000] == 0xAA && b[0x8001] == 0x50)) {
            memcpy(XE.flash, b, len);
            XE.rom_boot = true;
            rc = load_app(0x1000, err, el);
            free(b);
            return rc;
        }
        if (b[0] == 0xE9) {                       // app image alone: where the bootloader would find it
            if (app + len > XE.flash_size) { free(b); snprintf(err, el, "app image too large"); return -1; }
            memcpy(XE.flash + app, b, len);
        } else {
            memcpy(XE.flash, b, len);
            // Partition table at 0x8000: the factory app, else ota_0, else the first app.
            uint32_t pick = 0;
            for (uint32_t e = 0x8000; e + 32 <= 0x9000 && e + 32 <= XE.flash_size; e += 32) {
                const uint8_t *p = XE.flash + e;
                if (p[0] != 0xAA || p[1] != 0x50) break;
                if (p[2] != 0) continue;           // type app
                uint32_t o = le32(p + 4);
                if (p[3] == 0x00) { pick = o; break; }
                if (!pick) pick = o;
            }
            if (pick) app = pick;
        }
        rc = load_app(app, err, el);
    }
    free(b);
    return rc;
}

// What the ROM prints on UART0 before it jumps to an app at flash 0x1000 (text copied from a real board's log:
// POWERON_RESET, boot mode 0x13, DIO, 40 MHz flash). "ho 0 tail 12 room 4" followed a 76-byte segment on that board;
// the rule used here (segment length % 16 == 12) is inferred from two logs.
static void rom_puts(const char *s) { while (*s) x32_uart_tx((uint8_t)*s++); }
void x32_rom_boot_log(void)
{
    const uint8_t *h = XE.flash + 0x1000;
    static const char *mode[] = { "QIO", "QOUT", "DIO", "DOUT" };
    char line[160];
    rom_puts("ets Jun  8 2016 00:22:57\r\n\r\nrst:0x1 (POWERON_RESET),boot:0x13 (SPI_FAST_FLASH_BOOT)\r\n"
             "configsip: 0, SPIWP:0xee\r\nclk_drv:0x00,q_drv:0x00,d_drv:0x00,cs0_drv:0x00,hd_drv:0x00,wp_drv:0x00\r\n");
    snprintf(line, sizeof line, "mode:%s, clock div:%d\r\n", mode[h[2] & 3], (h[3] & 0xF) == 0xF ? 1 : 2);
    rom_puts(line);
    uint32_t pos = 0x1000 + 24;
    for (int i = 0; i < h[1]; i++) {
        uint32_t a = le32(XE.flash + pos), n = le32(XE.flash + pos + 4);
        pos += 8 + n;
        if (is_flash_vaddr(a)) continue;                      // flash-mapped segments are not copied by the ROM
        snprintf(line, sizeof line, "load:0x%08x,len:%u\r\n", a, n);
        rom_puts(line);
        if (n % 16 == 12) rom_puts("ho 0 tail 12 room 4\r\n");
    }
    snprintf(line, sizeof line, "entry 0x%08x\r\n", XE.entry);
    rom_puts(line);
}

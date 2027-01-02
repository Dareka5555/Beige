/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          Tests of the Epsons' BIOS window: the order in which the
 *          PC-286VS's and PC-386M's BIOSes copy themselves to RAM and run a
 *          routine at D0000h.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#define HAVE_STDARG_H
#include <beige/beige.h>
#include "cpu.h"
#include <beige/io.h>
#include <beige/mem.h>
#include <beige/pc98_epson.h>
#include <beige/pc98_rom.h>
#include <beige/plat_unused.h>

int mem_a20_alt, mem_a20_key, mem_a20_chipset, is386, cpu_16bitbus;

static struct {
    uint16_t port;
    uint8_t (*in)(uint16_t port, void *priv);
    void (*out)(uint16_t port, uint8_t val, void *priv);
    void *priv;
} ports[8];
static unsigned       port_count;
static mem_mapping_t *maps[8];
static unsigned       map_count;
static unsigned       checks, failures;

#define CHECK(cond)                                                    \
    do {                                                               \
        checks++;                                                      \
        if (!(cond)) {                                                 \
            failures++;                                                \
            printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                              \
    } while (0)

void
io_sethandler(uint16_t base, UNUSED(uint16_t size),
              uint8_t (*inb)(uint16_t addr, void *priv),
              UNUSED(uint16_t (*inw)(uint16_t addr, void *priv)),
              UNUSED(uint32_t (*inl)(uint16_t addr, void *priv)),
              void (*outb)(uint16_t addr, uint8_t val, void *priv),
              UNUSED(void (*outw)(uint16_t addr, uint16_t val, void *priv)),
              UNUSED(void (*outl)(uint16_t addr, uint32_t val, void *priv)),
              void *priv)
{
    ports[port_count].port   = base;
    ports[port_count].in     = inb;
    ports[port_count].out    = outb;
    ports[port_count++].priv = priv;
}

void
mem_mapping_add(mem_mapping_t *map, uint32_t base, uint32_t size,
                uint8_t (*read_b)(uint32_t addr, void *priv),
                uint16_t (*read_w)(uint32_t addr, void *priv),
                uint32_t (*read_l)(uint32_t addr, void *priv),
                void (*write_b)(uint32_t addr, uint8_t val, void *priv),
                void (*write_w)(uint32_t addr, uint16_t val, void *priv),
                void (*write_l)(uint32_t addr, uint32_t val, void *priv),
                UNUSED(uint8_t *exec), UNUSED(uint32_t flags), void *priv)
{
    map->base         = base;
    map->size         = size;
    map->read_b       = read_b;
    map->read_w       = read_w;
    map->read_l       = read_l;
    map->write_b      = write_b;
    map->write_w      = write_w;
    map->write_l      = write_l;
    map->priv         = priv;
    map->enable       = 1;
    maps[map_count++] = map;
}

void
mem_mapping_enable(mem_mapping_t *map)
{
    map->enable = 1;
}

void
mem_mapping_disable(mem_mapping_t *map)
{
    map->enable = 0;
}

void
flushmmucache(void)
{
}

void
mem_a20_recalc(void)
{
}

uint32_t
pc98_ipl_window_offset(uint32_t addr)
{
    return (addr & 0xfffff) - 0xe8000;
}

static mem_mapping_t *
mapping(uint32_t addr)
{
    for (unsigned i = 0; i < map_count; i++) {
        if (maps[i]->enable && (addr - maps[i]->base < maps[i]->size))
            return maps[i];
    }
    return NULL;
}

/* A word, FFFFh where nothing answers. */
static uint16_t
peek(uint32_t addr)
{
    const mem_mapping_t *map = mapping(addr);

    return map ? map->read_w(addr, map->priv) : 0xffff;
}

static void
poke(uint32_t addr, uint16_t val)
{
    const mem_mapping_t *map = mapping(addr);

    if (map)
        map->write_w(addr, val, map->priv);
}

static void
out(uint16_t port, uint8_t val)
{
    for (unsigned i = 0; i < port_count; i++) {
        if ((ports[i].port == port) && ports[i].out)
            ports[i].out(port, val, ports[i].priv);
    }
}

static int
decoded(uint16_t port)
{
    for (unsigned i = 0; i < port_count; i++) {
        if (ports[i].port == port)
            return 1;
    }
    return 0;
}

/* Two banks that differ in their last 32 KiB only. */
static uint8_t ipl[2 * PC98_IPL_WINDOW_SIZE];

static uint16_t
rom_word(unsigned bank, uint32_t addr)
{
    const uint8_t *p = &ipl[bank * PC98_IPL_WINDOW_SIZE + (addr - 0xe8000)];

    return (uint16_t) (p[0] | (p[1] << 8));
}

static void
test_shadow(int upper)
{
    port_count = map_count = 0;
    void *d    = pc98_epson_init(ipl, upper);

    CHECK(d != NULL);
    /* Power-on: the BIOS, from ROM, at each place it is decoded. */
    CHECK(peek(0xffff0) == rom_word(0, 0xffff0) && peek(0xfffff0) == rom_word(0, 0xffff0));
    CHECK((peek(0xfffffff0) == rom_word(0, 0xffff0)) == (is386 && !cpu_16bitbus));
    poke(0xe8000, 0x1234);
    CHECK(peek(0xe8000) == rom_word(0, 0xe8000));

    /* 043Dh is the reverse of NEC's, and only changes F8000h up. */
    out(0x43d, 2);
    CHECK(peek(0xf8000) == rom_word(1, 0xf8000) && peek(0xf7ffe) == rom_word(0, 0xf7ffe));
    out(0x43d, 0x12);
    CHECK(peek(0xf8000) == rom_word(1, 0xf8000));
    out(0x43d, 0);
    CHECK(peek(0xf8000) == rom_word(0, 0xf8000));

    /* Copy with E6h, compare with 2Ah, which protects it. */
    out(0xc07, 0xe6);
    for (uint32_t a = 0xe8000; a < 0x100000; a += 2)
        poke(a, peek(a));
    poke(0xffff4, 0xfd00);
    CHECK(peek(0xffff4) == rom_word(0, 0xffff4));
    out(0xc07, 0x2a);
    CHECK(peek(0xe8000) == rom_word(0, 0xe8000) && peek(0xffffe) == rom_word(0, 0xffffe) && peek(0xffff4) == 0xfd00);
    CHECK(peek(0xfffff4) == 0xfd00);
    poke(0xe8000, 0x1234);
    CHECK(peek(0xe8000) == rom_word(0, 0xe8000));
    /* The RAM hides the setup program too. */
    out(0x43d, 2);
    CHECK(peek(0xf8000) == rom_word(0, 0xf8000));
    out(0x43d, 0);
    /* 6Ah and A6h leave it as it was, the RAM or the ROM. */
    out(0xc07, 0x6a);
    CHECK(peek(0xffff4) == 0xfd00);
    out(0xc07, 0xa6);
    poke(0xe8000, 0x5678);
    CHECK(peek(0xffff4) == 0xfd00 && peek(0xe8000) == rom_word(0, 0xe8000));
    out(0xc07, 0xe6);
    for (int i = 0; i < 2; i++) {
        out(0xc07, i ? 0xa6 : 0x6a);
        CHECK(peek(0xffff4) == rom_word(0, 0xffff4));
        poke(0xe8000, i ? 0x1234 : 0x5678);
        CHECK(peek(0xe8000) == rom_word(0, 0xe8000));
    }
    out(0xc07, 0x2a);
    CHECK(peek(0xe8000) == 0x1234);
    /* A display mode change writes these here as well. */
    out(0xc07, 0xd8);
    out(0xc07, 0x4d);
    CHECK(peek(0xe8000) == 0x1234);

    /* A20, at 0C05h bit 0. */
    out(0xc05, 1);
    CHECK(mem_a20_alt == 2);
    out(0xc05, 0);
    CHECK(mem_a20_alt == 0);

    CHECK(decoded(0xc09) == upper && decoded(0xc0b) == upper);
    out(0xc07, 0xb7);
    poke(0xc0000, 0x5aa5);
    CHECK(peek(0xc0000) == (upper ? 0x5aa5 : 0xffff) && peek(0xc8000) == 0xffff);
    out(0xc07, 0x3b);
    CHECK(peek(0xc0000) == 0xffff && peek(0xe8000) == 0x1234);

    /* The routine at D0000h stays through E6h and 2Ah, and is there again the
     * next time. */
    out(0xc07, 0x6a);
    poke(0xd0000, 0xfafc);
    out(0xc07, 0xe6);
    CHECK(peek(0xd0000) == (upper ? 0xfafc : 0xffff));
    out(0xc07, 0x2a);
    CHECK(peek(0xd0000) == (upper ? 0xfafc : 0xffff));
    out(0xc07, 0xa6);
    CHECK(peek(0xd0000) == 0xffff);
    out(0xc07, 0x6a);
    CHECK(peek(0xd0000) == (upper ? 0xfafc : 0xffff));

    out(0x43d, 2);
    pc98_epson_reset(d);
    CHECK(peek(0xf8000) == rom_word(0, 0xf8000) && peek(0xd0000) == 0xffff);
    pc98_epson_close(d);
}

int
main(void)
{
    for (unsigned i = 0; i < sizeof(ipl); i++)
        ipl[i] = (uint8_t) (i * 7 + (i >> 8) + (i >> 16) * 31);
    memcpy(ipl + PC98_IPL_WINDOW_SIZE, ipl, 0x10000);
    test_shadow(0); /* 80286 */
    is386 = cpu_16bitbus = 1;
    test_shadow(1);
    cpu_16bitbus = 0;
    test_shadow(1);
    printf("PC-98 Epson: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

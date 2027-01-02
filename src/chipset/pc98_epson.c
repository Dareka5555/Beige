/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the Beige distribution.
 *
 *          The BIOS window (E8000h-FFFFFh) of Epson's PC-98 compatibles:
 *          a ROM that the firmware copies to RAM under the same addresses.
 *
 *          Worked out from what the PC-286VS's and the PC-386M's BIOSes do;
 *          there is no other source.
 *
 *          043Dh is the reverse of NEC's: 00h, the state at power-on, has
 *          the BIOS at F8000h-FFFFFh and 02h the setup program.  The 64 KiB
 *          below are the same in both.
 *
 *          0C05h bit 0 opens A20.  Without it POST stops at ERR:RA.
 *
 *          0C07h, every value the two BIOSes write:
 *            E6h  the window reads the ROM and writes the RAM
 *            2Ah  reads the RAM, which is write-protected: each word copied
 *                 is compared this way, and the machine runs like this
 *            6Ah  written by POST before the test of this RAM, when it still
 *                 runs from the ROM, and before the copy below
 *            A6h  after E6h, POST copies the ROM to the RAM with it; the
 *                 PC-386M's setup program, which has itself copied to the
 *                 RAM at E8000h and is started with 2Ah, writes it first
 *                 and runs on
 *            B7h  around a test of RAM at C0000h-C7FFFh (ERR:PA without it)
 *            3Bh  after that test: as 2Ah
 *          So bits 7 and 6 choose the ROM when both are set and the RAM when
 *          both are clear, and change nothing otherwise.  D8h and 4Dh also
 *          reach this port, from a display mode change that means 0C06h; bits
 *          1 and 5, set in all the values above, are not both set in them, and
 *          they are ignored.
 *
 *          The PC-386M also copies a routine to D0000h while bit 6 is set,
 *          compares it (ERR:VR if it differs) and runs it there, through
 *          E6h and 2Ah, to change the window it was called from; the setup
 *          program calls it there again later.  This RAM is shown from bit 6
 *          being set until a value with bit 7 and not bit 6.  Only 256 bytes
 *          of it are ever used, and its real size is not known.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include <beige/beige.h>
#include "cpu.h"
#include <beige/io.h>
#include <beige/mem.h>
#include <beige/pc98_epson.h>
#include <beige/pc98_rom.h>
#include <beige/plat_unused.h>

#define EPSON_SHADOW_ROM 0xc0 /* both set: the ROM; both clear: the RAM */
#define EPSON_SHADOW_D0  0x40 /* shows the RAM at D0000h */

typedef struct pc98_epson_t {
    const uint8_t *ipl;
    uint8_t        upper_ram;
    uint8_t        bank;   /* 043Dh */
    uint8_t        shadow; /* the window reads the RAM */
    uint8_t        ram[PC98_IPL_WINDOW_SIZE];
    uint8_t        c0000[0x8000];
    uint8_t        d0000[0x1000];
    mem_mapping_t  maps[3];
    mem_mapping_t  c0000_map;
    mem_mapping_t  d0000_map;
} pc98_epson_t;

static uint8_t
epson_rb(uint32_t addr, void *priv)
{
    const pc98_epson_t *d   = (const pc98_epson_t *) priv;
    const uint32_t      off = pc98_ipl_window_offset(addr);

    if (off >= PC98_IPL_WINDOW_SIZE)
        return 0xff;
    return d->shadow ? d->ram[off] : d->ipl[d->bank * PC98_IPL_WINDOW_SIZE + off];
}

static uint16_t
epson_rw(uint32_t addr, void *priv)
{
    return (uint16_t) (epson_rb(addr, priv) | (epson_rb(addr + 1, priv) << 8));
}

static uint32_t
epson_rl(uint32_t addr, void *priv)
{
    return epson_rw(addr, priv) | ((uint32_t) epson_rw(addr + 2, priv) << 16);
}

static void
epson_wb(uint32_t addr, uint8_t val, void *priv)
{
    pc98_epson_t  *d   = (pc98_epson_t *) priv;
    const uint32_t off = pc98_ipl_window_offset(addr);

    if (!d->shadow && (off < PC98_IPL_WINDOW_SIZE))
        d->ram[off] = val;
}

static void
epson_ww(uint32_t addr, uint16_t val, void *priv)
{
    epson_wb(addr, val & 0xff, priv);
    epson_wb(addr + 1, val >> 8, priv);
}

static void
epson_wl(uint32_t addr, uint32_t val, void *priv)
{
    epson_ww(addr, val & 0xffff, priv);
    epson_ww(addr + 2, val >> 16, priv);
}

static uint8_t *
epson_upper(uint32_t addr, pc98_epson_t *d)
{
    return (addr & 0x10000) ? &d->d0000[addr & (sizeof(d->d0000) - 1)] : &d->c0000[addr & (sizeof(d->c0000) - 1)];
}

static uint8_t
epson_upper_rb(uint32_t addr, void *priv)
{
    return *epson_upper(addr, (pc98_epson_t *) priv);
}

static uint16_t
epson_upper_rw(uint32_t addr, void *priv)
{
    return (uint16_t) (epson_upper_rb(addr, priv) | (epson_upper_rb(addr + 1, priv) << 8));
}

static uint32_t
epson_upper_rl(uint32_t addr, void *priv)
{
    return epson_upper_rw(addr, priv) | ((uint32_t) epson_upper_rw(addr + 2, priv) << 16);
}

static void
epson_upper_wb(uint32_t addr, uint8_t val, void *priv)
{
    *epson_upper(addr, (pc98_epson_t *) priv) = val;
}

static void
epson_upper_ww(uint32_t addr, uint16_t val, void *priv)
{
    epson_upper_wb(addr, val & 0xff, priv);
    epson_upper_wb(addr + 1, val >> 8, priv);
}

static void
epson_upper_wl(uint32_t addr, uint32_t val, void *priv)
{
    epson_upper_ww(addr, val & 0xffff, priv);
    epson_upper_ww(addr + 2, val >> 16, priv);
}

static void
epson_show(mem_mapping_t *map, int on)
{
    if (on)
        mem_mapping_enable(map);
    else
        mem_mapping_disable(map);
}

static void
epson_shadow_out(UNUSED(uint16_t port), uint8_t val, void *priv)
{
    pc98_epson_t *d = (pc98_epson_t *) priv;

    if ((val & 0x22) != 0x22)
        return;
    if (!(val & EPSON_SHADOW_ROM))
        d->shadow = 1;
    else if ((val & EPSON_SHADOW_ROM) == EPSON_SHADOW_ROM)
        d->shadow = 0;
    if (d->upper_ram) {
        epson_show(&d->c0000_map, (val & 0x90) == 0x90);
        if (val & EPSON_SHADOW_D0)
            epson_show(&d->d0000_map, 1);
        else if (val & 0x80)
            epson_show(&d->d0000_map, 0);
    }
    flushmmucache();
}

static void
epson_bank_out(UNUSED(uint16_t port), uint8_t val, void *priv)
{
    pc98_epson_t *d = (pc98_epson_t *) priv;

    if ((val & 0xfd) == 0x00) {
        d->bank = val >> 1;
        flushmmucache();
    }
}

static void
epson_a20_out(UNUSED(uint16_t port), uint8_t val, UNUSED(void *priv))
{
    mem_a20_key = mem_a20_chipset = 0;
    mem_a20_alt                   = (val & 1) ? 2 : 0;
    mem_a20_recalc();
}

/* The setup program sends commands to 0C09h, waiting for its bit 0 to clear
 * before each, and reads 0C0Bh.  What is behind them is not known: never busy,
 * and nothing set. */
static uint8_t
epson_setup_in(UNUSED(uint16_t port), UNUSED(void *priv))
{
    return 0x00;
}

void
pc98_epson_reset(void *priv)
{
    pc98_epson_t *d = (pc98_epson_t *) priv;

    d->bank   = 0;
    d->shadow = 0;
    if (d->upper_ram) {
        mem_mapping_disable(&d->c0000_map);
        mem_mapping_disable(&d->d0000_map);
    }
    flushmmucache();
}

void
pc98_epson_close(void *priv)
{
    free(priv);
}

void *
pc98_epson_init(const uint8_t *ipl, int upper_ram)
{
    static const uint32_t bases[3] = { 0x000e8000, 0x00fe8000, 0xfffe8000 };
    pc98_epson_t         *d        = (pc98_epson_t *) calloc(1, sizeof(pc98_epson_t));

    if (!d)
        return NULL;
    d->ipl       = ipl;
    d->upper_ram = !!upper_ram;
    for (int i = 0; i < 3; i++) {
        /* Only a processor with a 32-bit bus starts at FFFFFFF0h. */
        if ((i == 2) && (!is386 || cpu_16bitbus))
            break;
        mem_mapping_add(&d->maps[i], bases[i], PC98_IPL_WINDOW_SIZE,
                        epson_rb, epson_rw, epson_rl, epson_wb, epson_ww, epson_wl,
                        NULL, MEM_MAPPING_EXTERNAL, d);
    }
    if (d->upper_ram) {
        mem_mapping_add(&d->c0000_map, 0xc0000, sizeof(d->c0000),
                        epson_upper_rb, epson_upper_rw, epson_upper_rl,
                        epson_upper_wb, epson_upper_ww, epson_upper_wl,
                        NULL, MEM_MAPPING_EXTERNAL, d);
        mem_mapping_add(&d->d0000_map, 0xd0000, sizeof(d->d0000),
                        epson_upper_rb, epson_upper_rw, epson_upper_rl,
                        epson_upper_wb, epson_upper_ww, epson_upper_wl,
                        NULL, MEM_MAPPING_EXTERNAL, d);
        io_sethandler(0x0c09, 1, epson_setup_in, NULL, NULL, NULL, NULL, NULL, d);
        io_sethandler(0x0c0b, 1, epson_setup_in, NULL, NULL, NULL, NULL, NULL, d);
    }
    io_sethandler(0x043d, 1, NULL, NULL, NULL, epson_bank_out, NULL, NULL, d);
    io_sethandler(0x0c05, 1, NULL, NULL, NULL, epson_a20_out, NULL, NULL, d);
    io_sethandler(0x0c07, 1, NULL, NULL, NULL, epson_shadow_out, NULL, NULL, d);
    pc98_epson_reset(d);
    return d;
}

/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the Beige distribution.
 *
 *          The PC-9821Ce's settings: registers at AC6Ch (number; AC6Dh gets
 *          54h) and AC6Eh (data; AC6Fh gets 41h), as its firmware uses them.
 *
 *          00h      the settings' serial EEPROM, 64 words of 16 bits: bit 0
 *                   its data in when written, out when read, bit 1 its clock,
 *                   bit 2 its chip select
 *          10h-40h  what the ITF copies there from the EEPROM at each start;
 *                   10h bit 3: the built-in sound is off
 *          50h      processor speed: 1 low, 2 middle, 4 high
 *          52h      bit 0: the speed was just changed
 *          F0h      bit 0 going to 1 resets the processor
 *
 *          The ITF writes the speed and resets the processor for it to take
 *          effect, so the registers keep their contents through that.  The
 *          speed is only what the firmware reads back here: a slower
 *          processor is chosen in Settings.
 *
 *          The PC-9821As has the same ports.  Its ITF writes 10h-40h alone: its
 *          settings are in battery RAM, and it has a switch for the speed.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <beige/beige.h>
#include <beige/device.h>
#include <beige/io.h>
#include <beige/m_pc98.h>
#include <beige/nec_pc98.h>
#include <beige/nmc93cxx.h>

typedef struct pc9821ce_cfg_t {
    nmc93cxx_eeprom_t *eeprom;
    nec_pc98_t        *chipset;
    uint8_t            index;
    uint8_t            regs[256];
} pc9821ce_cfg_t;

static uint8_t
pc9821ce_cfg_in(uint16_t port, void *priv)
{
    pc9821ce_cfg_t *dev = (pc9821ce_cfg_t *) priv;

    if (port == 0xac6c)
        return dev->index;
    if ((dev->index == 0x00) && dev->eeprom)
        return (uint8_t) ((dev->regs[0] & 0xfeu) | (nmc93cxx_eeprom_read(dev->eeprom) ? 1u : 0u));
    return dev->regs[dev->index];
}

static void
pc9821ce_cfg_out(uint16_t port, uint8_t val, void *priv)
{
    pc9821ce_cfg_t *dev = (pc9821ce_cfg_t *) priv;

    if (port == 0xac6c) {
        dev->index = val;
        return;
    }
    const uint8_t old     = dev->regs[dev->index];
    dev->regs[dev->index] = val;
    if ((dev->index == 0x00) && dev->eeprom)
        nmc93cxx_eeprom_write(dev->eeprom, !!(val & 4u), !!(val & 2u), !!(val & 1u));
    else if (dev->index == 0x10)
        nec_pc98_set_board_sound(dev->chipset, 2, !(val & 8u));
    else if ((dev->index == 0xf0) && (val & ~old & 1u)) {
        dev->regs[0xf0] = 0;
        outb(0x00f0, 0x00);
    }
}

static void
pc9821ce_cfg_reset(void *priv)
{
    pc9821ce_cfg_t *dev = (pc9821ce_cfg_t *) priv;

    memset(dev->regs, 0, sizeof(dev->regs));
    dev->index = 0;
    if (dev->eeprom)
        nmc93cxx_eeprom_write(dev->eeprom, 0, 0, 0);
    nec_pc98_set_board_sound(dev->chipset, 2, 1);
}

static void *
pc9821as_cfg_init(const device_t *info)
{
    pc9821ce_cfg_t *dev = (pc9821ce_cfg_t *) calloc(1, sizeof(pc9821ce_cfg_t));

    if (!dev)
        return NULL;
    dev->chipset = (nec_pc98_t *) info->local;
    pc9821ce_cfg_reset(dev);
    io_sethandler(0xac6c, 1, pc9821ce_cfg_in, NULL, NULL, pc9821ce_cfg_out, NULL, NULL, dev);
    io_sethandler(0xac6e, 1, pc9821ce_cfg_in, NULL, NULL, pc9821ce_cfg_out, NULL, NULL, dev);
    return dev;
}

static void *
pc9821ce_cfg_init(const device_t *info)
{
    pc9821ce_cfg_t          *dev    = (pc9821ce_cfg_t *) pc9821as_cfg_init(info);
    nmc93cxx_eeprom_params_t params = {
        .type            = NMC_93C46_x16_64,
        .filename        = "pc9821ce_eeprom.nvr",
        .default_content = NULL /* the ITF finds it blank and writes the factory settings */
    };

    if (!dev)
        return NULL;
    dev->eeprom = (nmc93cxx_eeprom_t *) device_add_params(&nmc93cxx_device, &params);
    if (!dev->eeprom) {
        free(dev);
        return NULL;
    }
    pc9821ce_cfg_reset(dev);
    return dev;
}

static void
pc9821ce_cfg_close(void *priv)
{
    free(priv);
}

const device_t pc9821ce_cfg_device = {
    .name          = "NEC PC-9821Ce Settings",
    .internal_name = "pc9821ce_cfg",
    .flags         = 0,
    .local         = 0, /* the chipset */
    .init          = pc9821ce_cfg_init,
    .close         = pc9821ce_cfg_close,
    .reset         = pc9821ce_cfg_reset,
    .available     = NULL,
    .speed_changed = NULL,
    .force_redraw  = NULL,
    .config        = NULL
};

const device_t pc9821as_cfg_device = {
    .name          = "NEC PC-9821As Settings",
    .internal_name = "pc9821as_cfg",
    .flags         = 0,
    .local         = 0, /* the chipset */
    .init          = pc9821as_cfg_init,
    .close         = pc9821ce_cfg_close,
    .reset         = pc9821ce_cfg_reset,
    .available     = NULL,
    .speed_changed = NULL,
    .force_redraw  = NULL,
    .config        = NULL
};

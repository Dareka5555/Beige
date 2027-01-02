/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the Beige distribution.
 *
 *          The writable BIOS chip of the PCI and AGP Matrox cards, which
 *          Matrox's BIOS update programs rewrite in place.
 *
 *          The chip answers in the window ROMBASE puts it in. Writes reach
 *          it only while eepromwt is set (OPTION bit 20; OPTION2 bit 8 from
 *          the G100 on). The update programs lay that window over the frame
 *          buffer, where the ROM has precedence.
 *
 *          Up to the Millennium II the chip is a parallel flash: a 12 V
 *          28F part, or an Atmel one that writes whole pages. The
 *          Millennium has a switch that protects it. The Mystique 220's has
 *          128 KB, of which the card sees one half at a time: a general I/O
 *          pin of the graphics chip is its A16. Both halves hold the BIOS.
 *
 *          The G100 and G200 have a serial EEPROM behind the same window.
 *          The graphics chip turns consecutive dword writes into one page
 *          write of the EEPROM, which ends at a 128-byte boundary, at any
 *          other access, or when the next dword comes too late. An EEPROM
 *          with 64-byte pages wraps within its page then, which is how the
 *          update program finds the page size. Its write time (some ms, in
 *          which the card holds off the bus) is not emulated.
 *
 *          A chip that was written to is kept in the nvr folder. Its file
 *          is named after the card and the CRC of the BIOS it came with, so
 *          that another BIOS for the card starts from that BIOS.
 *
 *          Copyright 2027 Beige contributors.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <beige/beige.h>
#include <beige/device.h>
#include <beige/mem.h>
#include <beige/timer.h>
#include <beige/nvr.h>
#include <beige/plat.h>
#include <beige/flash.h>
#include "cpu.h"
#include <beige/vid_mga_rom.h>

#define SPI_BURST_USEC  15 /* two dwords queued, at 5 MHz and a bit per clock */
#define SPI_BURST_LIMIT 128

struct mga_rom_t {
    sst_t      *page_flash; /* Atmel */
    catalyst_t *flash_12v;  /* 28F */
    uint8_t    *data;       /* the chip's array */
    uint8_t    *factory;    /* as the card came */

    uint32_t size;
    uint32_t mask;     /* of the part the card sees at a time */
    uint32_t bank;     /* which part that is: 0 or 10000h */
    uint32_t spi_page; /* serial EEPROM's page size, 0 on the others */
    uint32_t spi_next; /* where the page write under way goes on */
    uint32_t spi_base; /* the EEPROM page it is in */
    uint64_t spi_last; /* when its last dword came */
    int      spi_open;

    int write_enable;
    int protect;

    mem_mapping_t mapping;

    char nvr_path[128];
};

static uint8_t
mga_rom_read(uint32_t addr, void *priv)
{
    mga_rom_t *dev = (mga_rom_t *) priv;

    addr          = (addr & dev->mask) | dev->bank;
    dev->spi_open = 0;

    if (dev->page_flash)
        return sst_flash_read(dev->page_flash, addr);
    if (dev->flash_12v)
        return catalyst_flash_read(dev->flash_12v, addr);
    return dev->data[addr];
}

static uint16_t
mga_rom_readw(uint32_t addr, void *priv)
{
    return mga_rom_read(addr, priv) | (mga_rom_read(addr + 1, priv) << 8);
}

static uint32_t
mga_rom_readl(uint32_t addr, void *priv)
{
    return mga_rom_readw(addr, priv) | ((uint32_t) mga_rom_readw(addr + 2, priv) << 16);
}

/* A write of len bytes to the serial EEPROM; only whole dwords make a longer page write. */
static void
mga_rom_spi_write(mga_rom_t *dev, uint32_t addr, uint32_t val, int len)
{
    /* The graphics chip's page write goes on by its own addresses, whatever the EEPROM's size. */
    addr &= 0xffff;

    if (!dev->spi_open || (len != 4) || (addr != dev->spi_next) ||
        ((tsc - dev->spi_last) > (SPI_BURST_USEC * (TIMER_USEC >> 32))))
        dev->spi_base = addr & (dev->size - 1) & ~(dev->spi_page - 1);

    for (int i = 0; i < len; i++)
        dev->data[dev->spi_base | ((addr + i) & (dev->spi_page - 1))] = val >> (i << 3);

    dev->spi_next = addr + len;
    dev->spi_last = tsc;
    dev->spi_open = (len == 4) && (dev->spi_next & (SPI_BURST_LIMIT - 1));
}

static void
mga_rom_write(uint32_t addr, uint8_t val, void *priv)
{
    mga_rom_t *dev = (mga_rom_t *) priv;

    if (!dev->write_enable || dev->protect)
        return;

    if (dev->page_flash)
        sst_flash_write(dev->page_flash, addr & dev->mask, val);
    else if (dev->flash_12v)
        catalyst_flash_write(dev->flash_12v, (addr & dev->mask) | dev->bank, val);
    else
        mga_rom_spi_write(dev, addr, val, 1);
}

static void
mga_rom_writew(uint32_t addr, uint16_t val, void *priv)
{
    mga_rom_write(addr, val & 0xff, priv);
    mga_rom_write(addr + 1, val >> 8, priv);
}

static void
mga_rom_writel(uint32_t addr, uint32_t val, void *priv)
{
    mga_rom_t *dev = (mga_rom_t *) priv;

    if (dev->spi_page && !(addr & 3)) {
        if (dev->write_enable && !dev->protect)
            mga_rom_spi_write(dev, addr, val, 4);
    } else {
        mga_rom_writew(addr, val & 0xffff, priv);
        mga_rom_writew(addr + 2, val >> 16, priv);
    }
}

void
mga_rom_map(mga_rom_t *dev, uint32_t base, uint32_t size)
{
    if (size == 0) {
        mem_mapping_disable(&dev->mapping);
        return;
    }

    mem_mapping_set_addr(&dev->mapping, base, size);
}

void
mga_rom_write_enable(mga_rom_t *dev, int enable)
{
    dev->write_enable = !!enable;
}

void
mga_rom_protect(mga_rom_t *dev, int protect)
{
    dev->protect = !!protect;
}

int
mga_rom_protected(const mga_rom_t *dev)
{
    return dev->protect;
}

void
mga_rom_set_bank(mga_rom_t *dev, int bank)
{
    const uint32_t offset = (bank && (dev->size > 0x10000)) ? 0x10000 : 0;

    if (offset == dev->bank)
        return;

    dev->bank = offset;
    mem_mapping_set_exec(&dev->mapping, dev->data + offset);
    flushmmucache(); /* the CPU may be running from the chip */
}

const uint8_t *
mga_rom_data(const mga_rom_t *dev)
{
    return dev->data;
}

static uint32_t
mga_rom_crc(const uint8_t *data, uint32_t len)
{
    uint32_t crc = 0xffffffff;

    while (len--) {
        crc ^= *data++;
        for (int i = 0; i < 8; i++)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320 : 0);
    }
    return ~crc;
}

mga_rom_t *
mga_rom_init(int chip, const char *name, const uint8_t *image, uint32_t image_len)
{
    mga_rom_t *dev = calloc(1, sizeof(mga_rom_t));
    FILE      *fp;

    if (chip == MGA_ROM_AT29C257) {
        sst_flash_cfg_t cfg = { 0 };

        dev->size       = 0x8000;
        cfg.image       = image;
        cfg.image_len   = MIN(image_len, dev->size);
        dev->page_flash = sst_flash_create(&atmel_flash_at29c256_device, &cfg);
        dev->data       = sst_flash_get_data(dev->page_flash);
    } else if (chip == MGA_ROM_35560) {
        dev->size     = 0x8000;
        dev->spi_page = 64;
        dev->data     = malloc(dev->size);
        memset(dev->data, 0xff, dev->size);
        memcpy(dev->data, image, MIN(image_len, dev->size));
    } else {
        const device_t *model;
        flash_cfg_t     cfg = { 0 };

        if (chip == MGA_ROM_M28F256)
            model = &st_m28f256_flash_device;
        else if (chip == MGA_ROM_M28F512)
            model = &st_m28f512_flash_device;
        else if (chip == MGA_ROM_AM28F512)
            model = &amd_am28f512_flash_device;
        else
            model = &ti_tms28f010b_flash_device;

        cfg.image      = image;
        cfg.image_len  = MIN(image_len, 0x10000);
        dev->flash_12v = catalyst_flash_create(model, &cfg);
        dev->size      = catalyst_flash_get_size(dev->flash_12v);
        dev->data      = catalyst_flash_get_data(dev->flash_12v);

        /* Both banks hold the BIOS. */
        if (dev->size > 0x10000)
            memcpy(dev->data + 0x10000, dev->data, 0x10000);
    }
    dev->mask = MIN(dev->size, 0x10000) - 1;

    dev->factory = malloc(dev->size);
    memcpy(dev->factory, dev->data, dev->size);

    snprintf(dev->nvr_path, sizeof(dev->nvr_path), "%s_%d_bios_%08x.bin", name, device_get_instance(),
             mga_rom_crc(dev->factory, dev->size));
    fp = nvr_fopen(dev->nvr_path, "rb");
    if (fp != NULL) {
        uint8_t *saved = malloc(dev->size);

        if (fread(saved, 1, dev->size, fp) == dev->size)
            memcpy(dev->data, saved, dev->size);
        free(saved);
        fclose(fp);
    }

    mem_mapping_add(&dev->mapping, 0, 0,
                    mga_rom_read, mga_rom_readw, mga_rom_readl,
                    mga_rom_write, mga_rom_writew, mga_rom_writel,
                    dev->data, MEM_MAPPING_EXTERNAL | MEM_MAPPING_ROM_WS, dev);
    mem_mapping_set_mask(&dev->mapping, dev->mask); /* a larger window repeats the chip */
    mem_mapping_disable(&dev->mapping);

    return dev;
}

void
mga_rom_close(mga_rom_t *dev)
{
    FILE *fp;

    if (dev == NULL)
        return;

    /* Keep a chip that was written to, also one written back to how it came. */
    if (memcmp(dev->data, dev->factory, dev->size) || ((fp = nvr_fopen(dev->nvr_path, "rb")) != NULL && !fclose(fp))) {
        fp = nvr_fopen(dev->nvr_path, "wb");
        if (fp != NULL) {
            fwrite(dev->data, 1, dev->size, fp);
            fclose(fp);
        } else
            warning("Unable to open %s for writing, please make sure your NVR folder is writable\n", dev->nvr_path);
    }

    if (dev->page_flash)
        sst_flash_destroy(dev->page_flash);
    else if (dev->flash_12v)
        catalyst_flash_destroy(dev->flash_12v);
    else
        free(dev->data);
    free(dev->factory);
    free(dev);
}

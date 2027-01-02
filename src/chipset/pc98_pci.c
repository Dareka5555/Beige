/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          NEC's own PCI devices on the PC-9821s with a PCI bus.
 *
 *          1033:0001, the bridge to the C-bus, takes every cycle that no PCI
 *          device claims. Its registers 50h-5Fh hold the memory ranges it
 *          answers and 60h-63h the interrupt line of each of the four PCI
 *          interrupts (bit 7: not connected). The ranges are kept but have no
 *          effect here: whatever nothing else decodes reaches the C-bus.
 *
 *          On the PC-9821Ra models the bridge is 1033:002C, seen on a real
 *          PC-9821Ra333, with the graphics device at revision 3.
 *
 *          1033:0009 is the PC-98 graphics. Only its identification is here;
 *          the display itself is vid_pc98.c's.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#define HAVE_STDARG_H
#include <beige/beige.h>
#include <beige/device.h>
#include <beige/pci.h>
#include <beige/chipset.h>
#include <beige/plat_unused.h>

typedef struct pc98_pci_t {
    uint8_t bridge[256];
    uint8_t graphics[256];
    uint8_t bridge_slot;
    uint8_t graphics_slot;
    uint8_t ra;
} pc98_pci_t;

static uint8_t
pc98_bridge_read(int func, int addr, UNUSED(int len), void *priv)
{
    const pc98_pci_t *dev = (pc98_pci_t *) priv;

    return func ? 0xff : dev->bridge[addr & 0xff];
}

static void
pc98_bridge_write(int func, int addr, UNUSED(int len), uint8_t val, void *priv)
{
    pc98_pci_t *dev = (pc98_pci_t *) priv;

    if (func)
        return;
    if (addr == 0x04)
        val = (val & 0x40) | 0x07;
    else if ((addr < 0x40) && (addr != 0x0d) && (addr != 0x3c))
        return;
    dev->bridge[addr & 0xff] = val;
    if ((addr >= 0x60) && (addr <= 0x63))
        pci_set_irq_routing(PCI_INTA + (addr - 0x60), ((val & 0x80) || ((val & 0x7f) > 15)) ? PCI_IRQ_DISABLED : (val & 0x0f));
}

static uint8_t
pc98_graphics_read(int func, int addr, UNUSED(int len), void *priv)
{
    const pc98_pci_t *dev = (pc98_pci_t *) priv;

    return func ? 0xff : dev->graphics[addr & 0xff];
}

static void
pc98_graphics_write(int func, int addr, UNUSED(int len), uint8_t val, void *priv)
{
    pc98_pci_t *dev = (pc98_pci_t *) priv;

    if (func)
        return;
    if (addr == 0x04)
        val &= 0x03;
    else if ((addr < 0x40) && (addr != 0x3c))
        return;
    dev->graphics[addr & 0xff] = val;
}

static void
pc98_pci_reset(void *priv)
{
    pc98_pci_t *dev = (pc98_pci_t *) priv;

    memset(dev->bridge, 0x00, sizeof(dev->bridge));
    dev->bridge[0x00] = 0x33;
    dev->bridge[0x01] = 0x10;
    dev->bridge[0x02] = dev->ra ? 0x2c : 0x01;
    dev->bridge[0x04] = 0x07;
    dev->bridge[0x07] = 0x02; /* medium DEVSEL timing */
    dev->bridge[0x08] = dev->ra ? 0x01 : 0x00;
    dev->bridge[0x0a] = 0x80;
    dev->bridge[0x0b] = 0x06;
    for (uint8_t i = 0; i < 4; i++) {
        dev->bridge[0x60 + i] = 0x80;
        pci_set_irq_routing(PCI_INTA + i, PCI_IRQ_DISABLED);
    }

    memset(dev->graphics, 0x00, sizeof(dev->graphics));
    dev->graphics[0x00] = 0x33;
    dev->graphics[0x01] = 0x10;
    dev->graphics[0x02] = 0x09;
    dev->graphics[0x04] = 0x03;
    dev->graphics[0x07] = 0x02;
    dev->graphics[0x08] = dev->ra ? 0x03 : 0x00;
    dev->graphics[0x0a] = 0x80;
    dev->graphics[0x0b] = 0x03;
}

static void *
pc98_pci_init(const device_t *info)
{
    pc98_pci_t *dev = (pc98_pci_t *) calloc(1, sizeof(pc98_pci_t));

    if (!dev)
        return NULL;
    dev->ra = (uint8_t) info->local;
    pci_add_card(PCI_ADD_SOUTHBRIDGE, pc98_bridge_read, pc98_bridge_write, dev, &dev->bridge_slot);
    pci_add_card(PCI_ADD_BRIDGE, pc98_graphics_read, pc98_graphics_write, dev, &dev->graphics_slot);
    pc98_pci_reset(dev);
    return dev;
}

static void
pc98_pci_close(void *priv)
{
    free(priv);
}

const device_t pc98_pci_device = {
    .name          = "NEC PC-98 PCI to C-bus bridge",
    .internal_name = "pc98_pci",
    .flags         = DEVICE_PCI,
    .local         = 0,
    .init          = pc98_pci_init,
    .close         = pc98_pci_close,
    .reset         = pc98_pci_reset,
    .available     = NULL,
    .speed_changed = NULL,
    .force_redraw  = NULL,
    .config        = NULL
};

const device_t pc98_pci_ra_device = {
    .name          = "NEC PC-98 PCI to C-bus bridge (PC-9821Ra)",
    .internal_name = "pc98_pci_ra",
    .flags         = DEVICE_PCI,
    .local         = 1,
    .init          = pc98_pci_init,
    .close         = pc98_pci_close,
    .reset         = pc98_pci_reset,
    .available     = NULL,
    .speed_changed = NULL,
    .force_redraw  = NULL,
    .config        = NULL
};

/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          Tests of NEC's PCI devices on the PC-9821s: their identification
 *          and the interrupt lines of the bridge to the C-bus.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#define HAVE_STDARG_H
#include <beige/beige.h>
#include <beige/device.h>
#include <beige/io.h>
#include <beige/pci.h>
#include <beige/chipset.h>

static struct {
    uint8_t type;
    uint8_t (*read)(int func, int addr, int len, void *priv);
    void (*write)(int func, int addr, int len, uint8_t val, void *priv);
    void *priv;
} cards[2];
static unsigned card_count, checks, failures;
static int      routing[4];

#define CHECK(cond)                                                    \
    do {                                                               \
        checks++;                                                      \
        if (!(cond)) {                                                 \
            failures++;                                                \
            printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                              \
    } while (0)

void
pci_add_card(uint8_t add_type, uint8_t (*read)(int func, int addr, int len, void *priv),
             void (*write)(int func, int addr, int len, uint8_t val, void *priv), void *priv, uint8_t *slot)
{
    cards[card_count].type    = add_type;
    cards[card_count].read    = read;
    cards[card_count].write   = write;
    cards[card_count++].priv  = priv;
    *slot                     = 0;
}

void
pci_set_irq_routing(int pci_int, int irq)
{
    routing[pci_int - PCI_INTA] = irq;
}

static uint8_t (*port_in)(uint16_t port, void *priv);
static void (*port_out)(uint16_t port, uint8_t val, void *priv);

void
io_sethandler(uint16_t base, uint16_t size, uint8_t (*inb)(uint16_t port, void *priv),
              uint16_t (*inw)(uint16_t port, void *priv), uint32_t (*inl)(uint16_t port, void *priv),
              void (*outb)(uint16_t port, uint8_t val, void *priv), void (*outw)(uint16_t port, uint16_t val, void *priv),
              void (*outl)(uint16_t port, uint32_t val, void *priv), void *priv)
{
    CHECK(base == 0x0a09 && size == 2 && !inw && !inl && !outw && !outl && priv);
    port_in  = inb;
    port_out = outb;
}

void
io_removehandler(uint16_t base, uint16_t size, uint8_t (*inb)(uint16_t port, void *priv),
                 uint16_t (*inw)(uint16_t port, void *priv), uint32_t (*inl)(uint16_t port, void *priv),
                 void (*outb)(uint16_t port, uint8_t val, void *priv), void (*outw)(uint16_t port, uint16_t val, void *priv),
                 void (*outl)(uint16_t port, uint32_t val, void *priv), void *priv)
{
    CHECK(base == 0x0a09 && size == 2 && !inw && !inl && !outw && !outl && priv && inb == port_in && outb == port_out);
}

static uint8_t
micon_in(void *dev, uint8_t index)
{
    port_out(0x0a09, index, dev);
    return port_in(0x0a0a, dev);
}

static void
micon_send(void *dev, uint8_t command)
{
    const uint8_t message[4] = { 0x80, command, 0x55, 0x00 };

    for (int i = 0; i < 4; i++) {
        CHECK(micon_in(dev, 0x10) & 0x02);
        port_out(0x0a09, 0x13, dev);
        port_out(0x0a0a, message[i], dev);
    }
}

static uint32_t
conf(unsigned card, int func, int addr)
{
    uint32_t v = 0;

    for (int i = 0; i < 4; i++)
        v |= (uint32_t) cards[card].read(func, addr + i, 1, cards[card].priv) << (8 * i);
    return v;
}

static void
set(unsigned card, int addr, uint8_t val)
{
    cards[card].write(0, addr, 1, val, cards[card].priv);
}

int
main(void)
{
    void *dev = pc98_pci_device.init(&pc98_pci_device);

    CHECK(dev != NULL && card_count == 2);
    CHECK(cards[0].type == PCI_ADD_SOUTHBRIDGE && conf(0, 0, 0x00) == 0x00011033 && conf(0, 0, 0x08) == 0x06800000);
    CHECK(conf(1, 0, 0x00) == 0x00091033 && conf(1, 0, 0x08) >> 24 == 0x03);
    CHECK(conf(0, 1, 0x00) == 0xffffffff && conf(1, 1, 0x00) == 0xffffffff);
    for (int i = 0; i < 4; i++)
        CHECK(routing[i] == PCI_IRQ_DISABLED);

    set(0, 0x00, 0x55);
    set(0, 0x0b, 0x55);
    set(1, 0x02, 0x55);
    CHECK(conf(0, 0, 0x00) == 0x00011033 && conf(0, 0, 0x08) == 0x06800000 && conf(1, 0, 0x00) == 0x00091033);

    /* As the Xa16 sets them: 00100000h-00EFFFFFh. */
    set(0, 0x50, 0x10);
    set(0, 0x52, 0xef);
    CHECK(conf(0, 0, 0x50) == 0x00ef0010);

    set(0, 0x60, 0x0a);
    set(0, 0x61, 0x06);
    set(0, 0x62, 0x8a);
    set(0, 0x63, 0x10);
    CHECK(routing[0] == 10 && routing[1] == 6 && routing[2] == PCI_IRQ_DISABLED && routing[3] == PCI_IRQ_DISABLED);
    set(0, 0x60, 0x80);
    CHECK(routing[0] == PCI_IRQ_DISABLED);
    set(0, 0x60, 0x05);
    pc98_pci_device.reset(dev);
    CHECK(routing[0] == PCI_IRQ_DISABLED && routing[1] == PCI_IRQ_DISABLED && conf(0, 0, 0x50) == 0);

    /* The microcontroller answers the three questions, and nothing else. */
    CHECK(micon_in(dev, 0x10) == 0x02 && micon_in(dev, 0x11) == 0xff && micon_in(dev, 0x20) == 0xff);
    micon_send(dev, 0x07);
    CHECK(micon_in(dev, 0x10) == 0x02);
    for (unsigned i = 0; i < 3; i++) {
        static const uint8_t questions[3] = { 0x10, 0x15, 0x18 };

        micon_send(dev, questions[i]);
        CHECK(micon_in(dev, 0x10) == 0x03 && micon_in(dev, 0x11) == 0x80);
        CHECK(micon_in(dev, 0x11) == questions[i] && micon_in(dev, 0x11) == 0x00);
    }
    /* What is left of an answer does not get into the next one. */
    micon_send(dev, 0x15);
    CHECK(micon_in(dev, 0x11) == 0x80 && micon_in(dev, 0x11) == 0x15);
    pc98_pci_device.reset(dev);
    CHECK(micon_in(dev, 0x10) == 0x02);
    /* A message starts with 80h. */
    port_out(0x0a09, 0x13, dev);
    port_out(0x0a0a, 0x15, dev);
    micon_send(dev, 0x15);
    CHECK(micon_in(dev, 0x10) == 0x03);

    pc98_pci_device.close(dev);

    /* The PC-9821Ra's, as a real PC-9821Ra333 identifies them. */
    card_count = 0;
    dev        = pc98_pci_ra_device.init(&pc98_pci_ra_device);
    CHECK(dev != NULL && card_count == 2);
    CHECK(conf(0, 0, 0x00) == 0x002c1033 && conf(0, 0, 0x08) == 0x06800001);
    CHECK(conf(1, 0, 0x00) == 0x00091033 && conf(1, 0, 0x08) == 0x03800003);
    pc98_pci_ra_device.close(dev);

    printf("PC-98 PCI: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

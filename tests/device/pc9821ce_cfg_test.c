/* The PC-9821Ce's settings registers at AC6Ch/AC6Eh: the EEPROM's lines, the
 * processor reset, and what is kept through it. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <beige/plat_unused.h>
#include "../../src/device/pc9821ce_cfg.c"

const device_t nmc93cxx_device = { .name = "EEPROM" };
struct nmc93cxx_eeprom_t {
    bool cs, sk, di, out;
};
static struct nmc93cxx_eeprom_t eeprom;
static unsigned                 cpu_resets, failures, handlers;

bool
nmc93cxx_eeprom_read(nmc93cxx_eeprom_t *dev)
{
    return dev->out;
}
void
nmc93cxx_eeprom_write(nmc93cxx_eeprom_t *dev, bool eecs, bool eesk, bool eedi)
{
    dev->cs = eecs;
    dev->sk = eesk;
    dev->di = eedi;
}
void *
device_add_params(const device_t *dev, void *params)
{
    return ((dev == &nmc93cxx_device) && (((nmc93cxx_eeprom_params_t *) params)->type == NMC_93C46_x16_64)) ? &eeprom : NULL;
}
static int sound = -1;
void
nec_pc98_set_board_sound(nec_pc98_t *d, uint8_t part, int on)
{
    (void) d;
    if (part == 2)
        sound = on;
}
void
outb(uint16_t port, uint8_t val)
{
    (void) val;
    cpu_resets += (port == 0x00f0);
}
void
io_sethandler(uint16_t base, uint16_t size, UNUSED(uint8_t (*inb)(uint16_t, void *)), UNUSED(uint16_t (*inw)(uint16_t, void *)),
              UNUSED(uint32_t (*inl)(uint16_t, void *)), UNUSED(void (*outb_)(uint16_t, uint8_t, void *)),
              UNUSED(void (*outw)(uint16_t, uint16_t, void *)), UNUSED(void (*outl)(uint16_t, uint32_t, void *)),
              UNUSED(void *priv))
{
    handlers += (size == 1) && ((base == 0xac6c) || (base == 0xac6e));
}

#define CHECK(what, cond)                     \
    do {                                      \
        if (!(cond)) {                        \
            fprintf(stderr, "FAIL: %s\n", what); \
            failures++;                       \
        }                                     \
    } while (0)

static void
set(void *d, uint8_t reg, uint8_t val)
{
    pc9821ce_cfg_out(0xac6c, reg, d);
    pc9821ce_cfg_out(0xac6e, val, d);
}
static uint8_t
get(void *d, uint8_t reg)
{
    pc9821ce_cfg_out(0xac6c, reg, d);
    return pc9821ce_cfg_in(0xac6e, d);
}

int
main(void)
{
    void *d = pc9821ce_cfg_device.init(&pc9821ce_cfg_device);

    CHECK("init", d != NULL);
    if (!d)
        return EXIT_FAILURE;
    CHECK("both ports decoded", handlers == 2);

    CHECK("sound on at first", sound == 1);
    set(d, 0x10, 0xde);
    CHECK("sound off", sound == 0);
    set(d, 0x10, 0xd6);
    CHECK("sound on", sound == 1);

    set(d, 0x00, 0x04);
    CHECK("chip select", eeprom.cs && !eeprom.sk && !eeprom.di);
    set(d, 0x00, 0x07);
    CHECK("clock and data", eeprom.cs && eeprom.sk && eeprom.di);
    eeprom.out = false;
    CHECK("data out 0", !(get(d, 0x00) & 1u));
    eeprom.out = true;
    set(d, 0x00, 0x04);
    CHECK("data out 1", get(d, 0x00) & 1u);

    set(d, 0x50, 0x04);
    set(d, 0x52, 0x01);
    set(d, 0xf0, 0x00);
    CHECK("no reset yet", cpu_resets == 0);
    set(d, 0xf0, 0x01);
    CHECK("one reset", cpu_resets == 1);
    CHECK("kept through it", (get(d, 0x50) == 0x04) && (get(d, 0x52) == 0x01));
    set(d, 0xf0, 0x00);
    set(d, 0xf0, 0x01);
    CHECK("a second one", cpu_resets == 2);

    pc9821ce_cfg_device.reset(d);
    CHECK("a machine reset clears them", (get(d, 0x50) == 0x00) && (get(d, 0x52) == 0x00) && !eeprom.cs);
    pc9821ce_cfg_device.close(d);

    /* The As: the same ports, without the EEPROM. */
    d = pc9821as_cfg_device.init(&pc9821as_cfg_device);
    CHECK("As init", d != NULL);
    if (d) {
        set(d, 0x10, 0xff);
        CHECK("As sound off", sound == 0);
        set(d, 0x10, 0xf7);
        CHECK("As sound on", sound == 1);
        eeprom.cs = false;
        set(d, 0x00, 0x04);
        CHECK("As has no EEPROM", !eeprom.cs && (get(d, 0x00) == 0x04));
        pc9821as_cfg_device.close(d);
    }
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}

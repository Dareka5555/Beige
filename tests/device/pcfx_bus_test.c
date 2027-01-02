/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the Beige distribution.
 *
 *          Tests of the PC-FXGA's bus between the PC and the card.
 *
 * Authors: Marcos Alves, <xeon4d@gmail.com>
 *
 *          Copyright 2027 Marcos Alves.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>
#include "pcfx_core.h"

/* The card's side */
extern void SCSICD_SetACK(bool set);
extern void SCSICD_SetRST(bool set);

static int failed;

#define CHECK(x)                                                \
    do {                                                        \
        if (!(x)) {                                             \
            fprintf(stderr, "line %d: %s\n", __LINE__, #x);     \
            failed = 1;                                         \
        }                                                       \
    } while (0)

static pcfx_core_bus_t
bus(void)
{
    pcfx_core_bus_t b;

    pcfx_core_bus_get(&b);
    return b;
}

static uint8_t
take(void)
{
    const uint8_t val = bus().data;

    SCSICD_SetACK(true);
    CHECK(bus().ack);
    SCSICD_SetACK(false);
    return val;
}

int
main(void)
{
    /* One byte by hand: ACK is the card's own. */
    pcfx_core_bus_out(1, 0, 1, 0);
    pcfx_core_bus_byte(0x70);
    CHECK(!bus().ack);
    CHECK(bus().pending == 1);
    CHECK(take() == 0x70);
    CHECK(!bus().ack);
    CHECK(bus().pending == 0);

    /* A block: NEC's program waits only for ACK to go before it changes the
       phase, so it has to stay until the card has every byte. */
    for (int i = 0; i < 16; i++)
        pcfx_core_bus_byte((uint8_t) (i * 3));
    for (int i = 0; i < 16; i++) {
        CHECK(bus().ack);
        CHECK(bus().pending == 16 - i);
        pcfx_core_bus_out(1, 0, 1, 0); /* as the card's thread does between bytes */
        CHECK(take() == (uint8_t) (i * 3));
    }
    CHECK(!bus().ack);
    CHECK(bus().pending == 0);

    /* A reset or a free bus drops what is left of one. */
    pcfx_core_bus_byte(1);
    pcfx_core_bus_byte(2);
    SCSICD_SetRST(true);
    CHECK(!bus().ack && bus().rst && (bus().pending == 0));
    SCSICD_SetRST(false);
    CHECK(bus().rst);
    pcfx_core_bus_clear_rst();
    CHECK(!bus().rst);
    pcfx_core_bus_byte(1);
    pcfx_core_bus_byte(2);
    pcfx_core_bus_out(0, 0, 0, 0);
    CHECK(!bus().ack && (bus().pending == 0));

    if (!failed)
        puts("PC-FXGA bus: passed");
    return failed;
}

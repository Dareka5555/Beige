/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the Beige distribution.
 *
 *          Tests of the PC-FXGA's 3D chip, the HuC6273: its interrupt, its
 *          buffers, its depth compare, its textures, and random commands.
 *
 * Authors: Marcos Alves, <xeon4d@gmail.com>
 *
 *          Copyright 2027 Marcos Alves.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The card's side */
extern void     HuC6273_Reset(void);
extern void     HuC6273_SetTime(uint32_t ts);
extern void     HuC6273_EndFrame(uint32_t ts_end);
extern int32_t  HuC6273_Update(int32_t timestamp);
extern void     HuC6273_FrameBoundary(void);
extern uint16_t HuC6273_Read16(uint32_t A);
extern uint8_t  HuC6273_Read8(uint32_t A);
extern void     HuC6273_Write16(uint32_t A, uint16_t V);
extern void     HuC6273_Write32(uint32_t A, uint32_t V);
extern void     HuC6273_RenderLine(uint32_t *target, int y, int width);
extern uint16_t PCFXIRQ_Read16(uint32_t A);
extern void     PCFXIRQ_Reset(void);

#define FIFO       0x00000
#define INT_MASK   0x0000C
#define INT_CLEAR  0x0000E
#define INT_STATUS 0x00010
#define DISPLAY    0x0002C
#define UNPACKED   0x20000

#define INT_TESYNC (1 << 9)
#define NEVER      0x7FFFFFFF

static int failed;

#define CHECK(x)                                            \
    do {                                                    \
        if (!(x)) {                                         \
            fprintf(stderr, "line %d: %s\n", __LINE__, #x); \
            failed = 1;                                     \
        }                                                   \
    } while (0)

static void
cmd(const uint16_t *w, int n)
{
    for (int i = 0; i < n; i++)
        HuC6273_Write16(FIFO, w[i]);
}
#define CMD(...)                              \
    do {                                      \
        const uint16_t w_[] = { __VA_ARGS__ }; \
        cmd(w_, sizeof(w_) / sizeof(w_[0]));  \
    } while (0)

static int
irq(void)
{
    return PCFXIRQ_Read16(0xE00) & 1;
}

static uint32_t
pixel(int x, int y)
{
    uint32_t line[256] = { 0 };

    HuC6273_RenderLine(line, y, 256);
    return line[x] & 0xFFFFFF;
}

static void
show(void)
{
    CMD(0x9502, 0x000D); /* swap at the next vertical blank */
    HuC6273_SetTime(300000);
    HuC6273_FrameBoundary();
    HuC6273_EndFrame(357000);
    HuC6273_SetTime(0);
}

static void
triangle(uint16_t colour, uint16_t z)
{
    CMD(0x200D, colour, 0xC000, 0xC000, z, colour, 0x4000, 0xC000, z, colour, 0x0000, 0x4000, z);
}

static void
test_interrupt(void)
{
    int32_t next;

    PCFXIRQ_Reset();
    HuC6273_Reset();
    CHECK(!irq());
    HuC6273_SetTime(1000);
    HuC6273_Write16(INT_MASK, INT_TESYNC);
    CHECK(!irq()); /* what is up already is not let through */

    /* With nothing to wait for it comes at once, and stays until cleared. */
    CMD(0xA201);
    CHECK(HuC6273_Read16(INT_STATUS) & INT_TESYNC);
    CHECK(irq());
    HuC6273_Write16(INT_CLEAR, 1);
    CHECK(irq());
    HuC6273_Write16(INT_CLEAR, INT_TESYNC);
    CHECK(!irq());

    /* After a triangle it waits for the three vertices. */
    triangle(0xF00, 0);
    CMD(0xA201);
    CHECK(!irq());
    next = HuC6273_Update(1001);
    CHECK(!irq() && (next > 1001) && (next < 3000));
    HuC6273_Update(next - 1);
    CHECK(!irq());
    CHECK(HuC6273_Update(next) == NEVER);
    CHECK(irq());

    /* Masked it goes, unmasked it is back. */
    HuC6273_Write16(INT_MASK, 0);
    CHECK(!irq());
    HuC6273_Write16(INT_MASK, INT_TESYNC);
    CHECK(irq());
    HuC6273_Reset();
    CHECK(!irq());
}

static void
test_buffers(void)
{
    static const uint16_t colour[4] = { 0xF00, 0x0F0, 0x00F, 0xFFF };
    static const uint32_t rgb[4]    = { 0xFF0000, 0x00FF00, 0x0000FF, 0xFFFFFF };

    /* Every picture after a reset is the one that was drawn. */
    HuC6273_Reset();
    for (int i = 0; i < 4; i++) {
        CMD(0xA007, 10, 20, 50, 60, colour[i], 0);
        CHECK(pixel(30, 40) != rgb[i]);
        show();
        CHECK(pixel(10, 20) == rgb[i]);
        CHECK(pixel(50, 60) == rgb[i]);
        CHECK(pixel(51, 60) == 0);
        CHECK(pixel(50, 61) == 0);
    }
}

static void
test_triangles(void)
{
    /* Corners at a quarter and three quarters of 256 x 256 */
    HuC6273_Reset();
    triangle(0xF00, 0);
    show();
    CHECK(pixel(128, 128) == 0xFF0000);
    CHECK(pixel(70, 190) == 0xFF0000);
    CHECK(pixel(70, 100) == 0);
    CHECK(pixel(128, 60) == 0);
    CHECK(pixel(128, 194) == 0);

    /* The nearer one stays, whichever is drawn first. */
    for (int i = 0; i < 2; i++) {
        HuC6273_Reset();
        CMD(0x9302, 0x0000);
        triangle(i ? 0xF00 : 0x0F0, i ? 0xC000 : 0xF000);
        triangle(i ? 0x0F0 : 0xF00, i ? 0xF000 : 0xC000);
        show();
        CHECK(pixel(128, 128) == 0x00FF00);
    }

    /* Behind the viewer, or past the far end: nothing */
    HuC6273_Reset();
    triangle(0xF00, 0x4000);
    show();
    CHECK(pixel(128, 128) == 0);

    /* Seen from the back, with and without back faces */
    for (int i = 0; i < 4; i++) {
        HuC6273_Reset();
        CMD(0x8602, (i & 1) ? 0x0004 : 0);
        if (i & 2)
            CMD(0x200D, 0xF00, 0x4000, 0xC000, 0, 0xF00, 0xC000, 0xC000, 0, 0xF00, 0x0000, 0x4000, 0);
        else
            triangle(0xF00, 0);
        show();
        CHECK(pixel(128, 128) == ((i == 3) ? 0u : 0xFF0000u));
    }
}

static uint32_t seed = 12345;

static uint32_t
rnd(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

/* Anything a program may send, in any order, must leave the rest of memory
   alone (run it under a sanitizer to know). */
static void
test_random(int count)
{
    static const uint8_t regs[] = { 0x04, 0x06, 0x08, 0x0A, 0x0C, 0x0E, 0x10, 0x18, 0x1A, 0x20, 0x22, 0x24, 0x26, 0x28, 0x2C, 0x2E, 0x3C, 0x60, 0x7E };
    uint32_t             line[1024];
    uint32_t             now = 0;

    HuC6273_Reset();
    for (int i = 0; i < count; i++) {
        const int op  = rnd() % 16;
        const int len = (rnd() % 4) ? (int) (1 + rnd() % 32) : (int) (rnd() % 256);

        HuC6273_SetTime(now += rnd() % 2000);
        HuC6273_Write16(FIFO, (uint16_t) ((op << 12) | ((rnd() % 16) << 8) | len));
        for (int j = 1; j < len; j++)
            HuC6273_Write16(FIFO, (uint16_t) ((rnd() & 1) ? rnd() : (rnd() % 256)));
        if (!(rnd() % 4))
            HuC6273_Write16(regs[rnd() % sizeof(regs)], (uint16_t) ((rnd() & 1) ? rnd() : (rnd() % 64)));
        if (!(rnd() % 4))
            HuC6273_Write32(0x10000 + (rnd() % 0x30000), rnd());
        HuC6273_Read16(rnd() & 0xFFFFF);
        HuC6273_Read8(rnd() & 0xFFFFF);
        HuC6273_Update((int32_t) now);
        if (now > 350000) {
            HuC6273_FrameBoundary();
            HuC6273_RenderLine(line, (int) (rnd() % 300) - 30, (rnd() & 1) ? 1024 : 256);
            HuC6273_EndFrame(now);
            now = 0;
        }
    }
    HuC6273_Reset();
}

int
main(int argc, char **argv)
{
    test_interrupt();
    test_buffers();
    test_triangles();
    test_random((argc > 1) ? atoi(argv[1]) : 3000);
    if (!failed)
        printf("OK\n");
    return failed;
}

/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the Beige distribution.
 *
 *          Tests of the PC-FXGA's 3D chip, the HuC6273: its interrupt, its
 *          buffers, its pixel engine, its sprites, its picture, and random
 *          commands.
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
extern void     HuC6273_HSync(uint32_t ts, int line);
extern uint16_t HuC6273_Read16(uint32_t A);
extern uint8_t  HuC6273_Read8(uint32_t A);
extern void     HuC6273_Write16(uint32_t A, uint16_t V);
extern void     HuC6273_Write32(uint32_t A, uint32_t V);
extern bool     HuC6273_Line(uint16_t *out, int line, int dots);
extern uint16_t PCFXIRQ_Read16(uint32_t A);
extern void     PCFXIRQ_Reset(void);

#define FIFO       0x00000
#define TEX_BANK   0x00006
#define MACRO_ADDR 0x00008
#define MACRO_SIZE 0x0000A
#define INT_MASK   0x0000C
#define INT_CLEAR  0x0000E
#define INT_STATUS 0x00010
#define READ_BACK  0x00012
#define H_TIMING   0x00014
#define V_TIMING   0x00016
#define SPR_TABLE  0x00018
#define SPR_START  0x0001A
#define COLLISION  0x0001C
#define CLIP_LEFT  0x00020
#define CLIP_TOP   0x00022
#define CLIP_RIGHT 0x00024
#define CLIP_BOT   0x00026
#define MISC       0x00028
#define DISPLAY    0x0002C
#define CONTROL    0x0002E
#define RASTER     0x0003C
#define PACKED     0x10000
#define UNPACKED   0x20000

#define INT_FSY    (1 << 1)
#define INT_RHIT   (1 << 15)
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

/* The dot at x, y of the picture on show */
static int
pixel(int x, int y)
{
    uint16_t line[342] = { 0 };

    HuC6273_Line(line, 22 + y, 256);
    return line[x];
}

/* What is in the buffer being drawn: the display one, or with z the Z one */
static int
stored(int x, int y, int z)
{
    CMD(0x9102, 0x0006 | z);
    CMD(0x7003, x, y);
    return HuC6273_Read16(READ_BACK);
}

static void
frame(void)
{
    for (int i = 0; i < 263; i++)
        HuC6273_HSync(i * 1365, i);
    HuC6273_EndFrame(263 * 1365);
    HuC6273_SetTime(0);
}

static void
show(void)
{
    CMD(0x9502, 0x000D); /* swap at the next vertical blank */
    frame();
}

/* After a reset: on the screen, buffers cleared at each swap, and colours that
   are palette numbers as they are, or (ic) intensity and colour. */
static void
start(int ic)
{
    HuC6273_Reset();
    HuC6273_Write16(MISC, 0x8000);
    HuC6273_Write16(H_TIMING, 0x9EBD);
    HuC6273_Write16(V_TIMING, 0x8316);
    HuC6273_Write16(DISPLAY, 0x0200);
    HuC6273_Write16(CLIP_TOP, 0);
    HuC6273_Write16(CLIP_RIGHT, 255);
    if (ic)
        CMD(0x8602, 0x0001);
    CMD(0x9302, ic ? 0x0200 : 0x0600);
    show();
}

static void
triangle(uint16_t colour, uint16_t z)
{
    CMD(0x200D, colour, 0xC000, 0xC000, z, colour, 0x4000, 0xC000, z, colour, 0x0000, 0x4000, z);
}

/* The same with a texture, one texel of it */
static void
textured(uint16_t u, uint16_t v)
{
    CMD(0x2410, u, v, 0xC000, 0xC000, 0, u, v, 0x4000, 0xC000, 0, u, v, 0x0000, 0x4000, 0);
}

static void
sprite(const uint16_t *words)
{
    for (int i = 0; i < 16; i++)
        HuC6273_Write16(PACKED + 0xFF00 + i * 2, words[i]);
    HuC6273_Write16(SPR_TABLE, 7);
    HuC6273_Write16(SPR_START, 0xF801);
}
#define SPRITE(...)                            \
    do {                                       \
        const uint16_t s_[16] = { __VA_ARGS__ }; \
        sprite(s_);                            \
    } while (0)

static void
texel(int x, int y, uint16_t v)
{
    HuC6273_Write16(UNPACKED + (y * 256 + x) * 2, v);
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
    /* Nothing shows before the first swap, nor while the HuC6270 is the one
       connected. */
    start(0);
    CMD(0xA007, 0, 0, 255, 255, 0x123, 0);
    show();
    CHECK(pixel(0, 0) == 0x123);
    HuC6273_Write16(DISPLAY, 0x1200);
    CHECK(pixel(0, 0) == 0x123);
    show();
    CHECK(pixel(0, 0) == 0);
    {
        uint16_t line[256] = { 7 };
        HuC6273_Write16(MISC, 0);
        CHECK(!HuC6273_Line(line, 22, 256) && (line[0] == 7));
    }

    /* Every picture is the one that was drawn. */
    start(0);
    for (int i = 1; i < 5; i++) {
        CMD(0xA007, 10, 20, 50, 60, i, 0);
        CHECK(pixel(30, 40) != i);
        show();
        CHECK(pixel(10, 20) == i);
        CHECK(pixel(50, 60) == i);
        CHECK(pixel(51, 60) == 0);
        CHECK(pixel(50, 61) == 0);
    }

    /* The chip has two buffers: without a clear the last but one is back. */
    start(0);
    HuC6273_Write16(DISPLAY, 0x0000);
    for (int i = 1; i < 6; i++) {
        CMD(0xA007, i, 0, i, 0, i, 0);
        show();
        for (int j = 1; j <= i; j++)
            CHECK(pixel(j, 0) == (((i - j) & 1) ? 0 : j));
    }

    /* A buffer chosen by its number, twice the same one */
    start(0); /* buffer 1 is in front, buffer 0 drawn */
    HuC6273_Write16(DISPLAY, 0x0000);
    CMD(0xA007, 0, 0, 9, 9, 0x11, 0);
    CMD(0x9502, 0x0009);
    frame();
    CHECK(pixel(0, 0) == 0x11);
    CMD(0xA007, 0, 0, 9, 9, 0x22, 0);
    CMD(0x9502, 0x0009);
    frame();
    CHECK(pixel(0, 0) == 0x11);
    CMD(0x9502, 0x000B);
    frame();
    CHECK(pixel(0, 0) == 0x22);
    CMD(0x9502, 0x000F); /* does nothing */
    frame();
    CHECK(pixel(0, 0) == 0x22);

    /* All 16 bits are kept, but for what the pixel mask forbids; Z always. */
    start(0);
    CMD(0xA007, 0, 0, 9, 9, 0xFFFF, 0x1234);
    CHECK(stored(5, 5, 0) == 0xFFFF && stored(5, 5, 1) == 0x1234);
    CMD(0x9202, 0x3FF0);
    CMD(0xA007, 0, 0, 9, 9, 0, 0x4321);
    CHECK(stored(5, 5, 0) == 0xC00F && stored(5, 5, 1) == 0x4321);
    CMD(0x9202, 0xFFFF);
    CMD(0x9102, 0x0002);
    CMD(0xA007, 0, 0, 9, 9, 0x0AAA, 0x9999);
    CHECK(stored(5, 5, 0) == 0x0AAA && stored(5, 5, 1) == 0x4321);
    CMD(0x9102, 0x0004);
    CMD(0xA007, 0, 0, 9, 9, 0x0BBB, 0x9999);
    CHECK(stored(5, 5, 0) == 0x0AAA && stored(5, 5, 1) == 0x9999);

    /* Pictures sent, with one Z and with one each */
    CMD(0x6008, 0x0777, 3, 4, 4, 4, 0x8001, 0x8002);
    CHECK(stored(3, 4, 0) == 0x8001 && stored(4, 4, 0) == 0x8002 && stored(4, 4, 1) == 0x0777);
    CMD(0x6209, 3, 4, 4, 4, 0x0011, 0x0022, 0x0033, 0x0044);
    CHECK(stored(3, 4, 0) == 0x0011 && stored(3, 4, 1) == 0x0022 && stored(4, 4, 0) == 0x0033 && stored(4, 4, 1) == 0x0044);
}

static void
test_clear(void)
{
    /* The clear colour and Z; a register written after the swap command still
       counts, and the clear mask keeps bits. */
    start(0);
    CMD(0xA007, 0, 0, 255, 255, 0xFFFF, 0xAAAA);
    show();
    CMD(0xA007, 0, 0, 255, 255, 0xFFFF, 0xAAAA);
    CMD(0x9A02, 0x0FFF);
    CMD(0x9602, 0x1111);
    CMD(0x9502, 0x000D);
    CMD(0x9602, 0x2042);
    CMD(0x9402, 0x1357);
    frame();
    CHECK(stored(7, 7, 0) == 0xF042 && stored(7, 7, 1) == 0x1357);

    /* From a texture, scrolled past its edge: the next bank, round again, or
       the clear colour */
    for (int i = 0; i < 3; i++) {
        start(0);
        HuC6273_Write16(TEX_BANK, 4);
        texel(10, 0, 0x104);
        HuC6273_Write16(TEX_BANK, 5);
        texel(0, 0, 0x105);
        CMD(0x9902, 4);
        CMD(0x9602, 0x5009);
        CMD(0x9B02, (i == 0) ? 0x000A : (i == 1) ? 0xA00A : 0x200A);
        CMD(0x9C02, 0x2000);
        HuC6273_Write16(DISPLAY, 0x0400);
        show();
        CHECK(stored(0, 0, 0) == 0x5104);
        CHECK(stored(246, 0, 0) == ((i == 2) ? 0x5009 : ((i == 0) ? 0x5105 : 0x5000)));
        CHECK(stored(0, 255, 0) == 0x5000);
    }

    /* Its intensity halved, a quarter, doubled */
    for (int i = 0; i < 4; i++) {
        static const int want[4] = { 0x0A05, 0x0505, 0x0285, 0x0FC5 };
        start(1);
        CMD(0x9702, 0x0FC7);
        texel(0, 0, 0x145);
        CMD(0x9902, i << 8);
        HuC6273_Write16(DISPLAY, 0x0400);
        show();
        CHECK(stored(0, 0, 0) == want[i]);
    }

    /* The old picture copied to a texture */
    start(0);
    show();
    CMD(0xA007, 0, 0, 255, 255, 0x0155, 0);
    show();
    CMD(0x9902, 9);
    HuC6273_Write16(DISPLAY, 0x0A00);
    show(); /* the buffer with 155h is the one cleared */
    HuC6273_Write16(TEX_BANK, 9);
    CHECK(HuC6273_Read16(UNPACKED + 2 * 0x8080) == 0x155);

    /* The hidden clear: what was not drawn is the clear colour, and whatever
       its depth the first pixel passes. */
    start(0);
    HuC6273_Write16(DISPLAY, 0x0080);
    CMD(0x9302, 0x0400);
    CMD(0x9202, 0x3FFF);
    CMD(0x9602, 0x0031);
    CMD(0x9402, 0xFFFF);
    show();
    CMD(0x9202, 0xFFFF);
    CMD(0xA007, 0, 0, 255, 255, 0x0077, 0xFFFF); /* as not drawn: bits 13..12 are 0 */
    CMD(0x9202, 0x3FFF);
    triangle(0x44, 0xC000);
    show();
    CHECK(pixel(128, 128) == 0x44);
    CHECK(pixel(0, 0) == 0x31);
    triangle(0x45, 0xC000);
    show();
    show();
    CHECK(pixel(128, 128) == 0x31);
}

static void
test_triangles(void)
{
    /* Corners at a quarter and three quarters of 256 x 256 */
    start(0);
    triangle(0x123, 0);
    show();
    CHECK(pixel(128, 128) == 0x123);
    CHECK(pixel(70, 190) == 0x123);
    CHECK(pixel(70, 100) == 0);
    CHECK(pixel(128, 60) == 0);
    CHECK(pixel(128, 194) == 0);

    /* The nearer one stays, whichever is drawn first. */
    for (int i = 0; i < 2; i++) {
        start(0);
        CMD(0x9302, 0x0400);
        triangle(i ? 1 : 2, i ? 0xC000 : 0xF000);
        triangle(i ? 2 : 1, i ? 0xF000 : 0xC000);
        show();
        CHECK(pixel(128, 128) == 2);
    }

    /* Behind the viewer, or past the far end: nothing */
    start(0);
    triangle(1, 0x4000);
    show();
    CHECK(pixel(128, 128) == 0);

    /* Seen from the back, with and without back faces */
    for (int i = 0; i < 4; i++) {
        start(0);
        CMD(0x8602, (i & 1) ? 0x0004 : 0);
        if (i & 2)
            CMD(0x200D, 1, 0x4000, 0xC000, 0, 1, 0xC000, 0xC000, 0, 1, 0x0000, 0x4000, 0);
        else
            triangle(1, 0);
        show();
        CHECK(pixel(128, 128) == ((i == 3) ? 0 : 1));
    }

    /* The mesh, for 3D only */
    start(0);
    CMD(0x8902, 0x0020); /* x 1, y 1 of every 4 x 4 */
    triangle(1, 0);
    CMD(0xA007, 0, 0, 3, 3, 9, 0);
    show();
    CHECK(pixel(129, 129) == 1);
    CHECK(pixel(128, 129) == 0 && pixel(129, 128) == 0 && pixel(130, 130) == 0);
    CHECK(pixel(0, 0) == 9);
    CMD(0x8602, 0x0100);
    triangle(1, 0);
    show();
    CHECK(pixel(128, 129) == 1);

    /* The window, in the order left, top, right, bottom */
    start(0);
    CMD(0x8705, 120, 130, 140, 150);
    triangle(1, 0);
    show();
    CHECK(pixel(120, 130) == 1 && pixel(140, 150) == 1);
    CHECK(pixel(119, 140) == 0 && pixel(141, 140) == 0 && pixel(130, 129) == 0 && pixel(130, 151) == 0);
}

static void
test_pixels(void)
{
    /* Intensity and colour packed to 9 bits by the I-C mask */
    static const struct { uint16_t mask, in, out; } pack[] = {
        { 0x0E3F, 0x0A15, 0x155 }, { 0x0FC7, 0x0A05, 0x145 }, { 0x0F8F, 0x0A89, 0x159 }, { 0x0F1F, 0x0B11, 0x171 }
    };
    for (int i = 0; i < 4; i++) {
        start(1);
        CMD(0x9702, pack[i].mask);
        triangle(pack[i].in, 0);
        CMD(0x6106, 7, 8, 7, 8, pack[i].in);
        CMD(0x7103, 7, 8);
        CHECK(HuC6273_Read16(READ_BACK) == pack[i].in);
        CHECK(HuC6273_Read16(UNPACKED + 2 * (8 * 256 + 7)) == pack[i].out);
        CHECK(stored(128, 128, 0) == (0xF000 | pack[i].in));
        show();
        CHECK(pixel(128, 128) == pack[i].out);
    }

    /* A texel of 0 leaves everything as it was. */
    start(0);
    texel(3, 4, 0x1F0);
    CMD(0xA007, 0, 0, 255, 255, 0x0005, 0x0006);
    textured(3, 4);
    CHECK(stored(128, 128, 0) == 0xF1F0 && stored(128, 128, 1) == 0xFFFF);
    CMD(0xA007, 0, 0, 255, 255, 0x0005, 0x0006);
    textured(4, 4);
    CHECK(stored(128, 128, 0) == 0x0005 && stored(128, 128, 1) == 0x0006);

    /* The primitive's intensity in place of the texel's */
    start(1);
    CMD(0x9702, 0x0FC7);
    texel(3, 4, 0x145);
    CMD(0x8D02, 0x0700);
    CMD(0x9302, 0x0230);
    textured(3, 4);
    CHECK(stored(128, 128, 0) == 0xF705);

    /* Shadow: darker by one or two bits, brighter, and Z as usual */
    start(1);
    for (int i = 0; i < 4; i++) {
        static const int control[4] = { 0x1200, 0x9200, 0x3200, 0xB200 };
        static const int want[4]    = { 0xF415, 0xF215, 0xFFD5, 0xFFD5 };
        CMD(0xA007, 0, 0, 255, 255, 0x0815, 0);
        CMD(0x9302, control[i]);
        triangle(0x0FFF, 0);
        CHECK(stored(128, 128, 0) == want[i] && stored(128, 128, 1) == 0xFFFF);
    }

    /* Flash: intensity, colour, both */
    start(1);
    CMD(0x9802, 0x0555);
    for (int i = 1; i < 4; i++) {
        static const int want[4] = { 0, 0xFA95, 0xF56A, 0xF555 };
        CMD(0x9302, 0x0200 | i);
        triangle(0x0AAA, 0);
        CHECK(stored(128, 128, 0) == want[i]);
    }

    /* Fog: brighter with Z (just under half way: 31 more), or darker; no Z with FWOZ */
    start(1);
    for (int i = 0; i < 3; i++) {
        static const int control[3] = { 0x0248, 0x024C, 0x4248 };
        static const int want[3]    = { 0xFA55, 0xF015, 0xF295 };
        CMD(0x9302, control[i]);
        triangle(0x0295, 0xC000);
        CHECK(stored(128, 128, 0) == want[i]);
    }

    /* Dither: the number in bits 15..13 decides about the step between 1 and 2
       of a 3-bit intensity. */
    start(1);
    CMD(0x9202, 0xFFFF);
    CMD(0xA007, 0, 0, 255, 255, 0x0000, 0);
    CMD(0xA007, 0, 0, 128, 255, 0xE000, 0);
    CMD(0x9202, 0x0FFF);
    CMD(0x9302, 0x4208);
    triangle(0x0315, 0);
    show();
    CHECK(pixel(128, 128) == 0x095);
    CHECK(pixel(129, 128) == 0x055);
}

static void
test_memory(void)
{
    /* The packed and the unpacked window are the same memory, 9 bits wide. */
    start(0);
    HuC6273_Write16(TEX_BANK, 3);
    HuC6273_Write16(UNPACKED, 0xFFFF);
    HuC6273_Write16(UNPACKED + 2, 0x0123);
    CHECK(HuC6273_Read16(UNPACKED) == 0x01FF);
    CHECK(HuC6273_Read16(PACKED) == 0x23FF);
    HuC6273_Write16(PACKED, 0x5678);
    CHECK(HuC6273_Read16(UNPACKED) == 0x0078 && HuC6273_Read16(UNPACKED + 2) == 0x0056);
    HuC6273_Write32(PACKED + 4, 0x11223344);
    CHECK(HuC6273_Read16(PACKED + 4) == 0x3344 && HuC6273_Read16(PACKED + 6) == 0x1122);

    /* A command in one 32-bit write, the header in the low half */
    HuC6273_Write32(FIFO, 0x00059102);
    CMD(0xD101);
    CHECK(HuC6273_Read16(READ_BACK) == 5);
    CMD(0x9102, 6);

    /* A macro that runs on into the next bank */
    {
        static const uint16_t w[] = { 0xA007, 0, 0, 9, 9, 0x0066, 0, 0xBEEF };
        for (int i = 0; i < 8; i++) {
            HuC6273_Write16(TEX_BANK, 3 + (i >= 4));
            HuC6273_Write16(PACKED + ((0xFFF8 + i * 2) & 0xFFFF), w[i]);
        }
        HuC6273_Write16(TEX_BANK, 3);
        HuC6273_Write16(MACRO_ADDR, 0xFFF8);
        HuC6273_Write16(MACRO_SIZE, 16);
        show();
        CHECK(pixel(5, 5) == 0x66);
    }
}

static void
test_sprites(void)
{
    /* 2 x 2 texels at 16, 32 of bank 2: 1 2 / 3 4 */
    start(0);
    HuC6273_Write16(TEX_BANK, 2);
    for (int i = 0; i < 4; i++)
        texel(16 + (i & 1), 32 + (i >> 1), i + 1);
    HuC6273_Write16(TEX_BANK, 0);

#define SRC 0x2010
    SPRITE(0x2002, 0, 10, 10, 0x0101, SRC);
    SPRITE(0x2102, 0, 20, 10, 0x0101, SRC); /* mirrored */
    SPRITE(0x2202, 0, 30, 10, 0x0101, SRC); /* upside down */
    SPRITE(0x6002, 0, 40, 10, 0x0303, SRC, 0, 0x0101, 0, 0, 0x0080, 0);                     /* twice the size */
    SPRITE(0x6002, 0, 50, 10, 0x0101, SRC, 0, 0x0101, 0, 1, 0, 0xFF00);                     /* turned */
    SPRITE(0x2002, 0, 0x3FF, 0x1FF, 0x0101, SRC);                                          /* half off the corner */
    SPRITE(0x0002, 0, 60, 10, 0x0101, SRC);                                                 /* off */
    HuC6273_Write16(CLIP_LEFT, 71);
    SPRITE(0x2002, 0, 70, 10, 0x0101, SRC); /* cut */
    HuC6273_Write16(CLIP_LEFT, 0);
    show();
    CHECK(pixel(10, 10) == 1 && pixel(11, 10) == 2 && pixel(10, 11) == 3 && pixel(11, 11) == 4 && pixel(12, 10) == 0);
    CHECK(pixel(20, 10) == 2 && pixel(21, 10) == 1 && pixel(20, 11) == 4);
    CHECK(pixel(30, 10) == 3 && pixel(30, 11) == 1);
    CHECK(pixel(40, 10) == 1 && pixel(41, 10) == 2 && pixel(42, 10) == 2 && pixel(43, 10) == 0);
    CHECK(pixel(50, 10) == 3 && pixel(51, 10) == 1 && pixel(50, 11) == 4 && pixel(51, 11) == 2);
    CHECK(pixel(0, 0) == 4 && pixel(1, 0) == 0);
    CHECK(pixel(60, 10) == 0 && pixel(70, 10) == 0 && pixel(71, 10) == 2);

    /* A table: each line its own place and step */
    {
        static const uint16_t t[8] = { 1, 1, 0xFF00, 0, 0, 0, 0x0100, 0 };
        HuC6273_Write16(TEX_BANK, 6);
        for (int i = 0; i < 8; i++)
            HuC6273_Write16(PACKED + 0x40 + i * 2, t[i]);
        HuC6273_Write16(TEX_BANK, 0);
        SPRITE(0x8002, 0, 10, 10, 0x0101, SRC, 0, 0x0101, 0, 0, 0, 0, 6, 0x0040);
        show();
        CHECK(pixel(10, 10) == 4 && pixel(11, 10) == 3 && pixel(10, 11) == 1 && pixel(11, 11) == 2);
    }

    /* Flags, collision, and drawing flags alone */
    CMD(0xA007, 0, 0, 255, 255, 0x0050, 0);
    HuC6273_Write16(COLLISION, 0);
    HuC6273_Write16(COLLISION + 2, 0);
    SPRITE(0x2002, 0x8012, 10, 10, 0x0101, SRC);
    CHECK(HuC6273_Read16(COLLISION) == 0);
    CHECK(stored(10, 10, 0) == 0x1001);
    SPRITE(0x2002, 0xC521, 11, 11, 0x0101, SRC);
    CHECK(HuC6273_Read16(COLLISION + 2) == 0x0010);
    CHECK(stored(11, 11, 0) == 0x3004 && stored(12, 12, 0) == 0x2050);
    HuC6273_Write16(MISC, 0xC000); /* ghosts are drawn after all */
    SPRITE(0x2002, 0x4000, 30, 30, 0x0101, SRC);
    CHECK(stored(30, 30, 0) == 1);
    HuC6273_Write16(MISC, 0xA000); /* or everything is one */
    SPRITE(0x2002, 0x0000, 40, 40, 0x0101, SRC);
    CHECK(stored(40, 40, 0) == 0x50);
    HuC6273_Write16(MISC, 0x8000);

    /* Depth: the same Z passes, a farther one does not */
    CMD(0x9302, 0x0400);
    CMD(0xA007, 0, 0, 255, 255, 0x0050, 0x8000);
    SPRITE(0x4002, 0x3000, 10, 10, 0x0101, SRC, 0x7FFF);
    CHECK(stored(10, 10, 0) == 0x50 && stored(10, 10, 1) == 0x8000);
    SPRITE(0x4002, 0x2000, 10, 10, 0x0101, SRC, 0x8000);
    CHECK(stored(10, 10, 0) == 1 && stored(10, 10, 1) == 0x8000);
    SPRITE(0x4002, 0x1000, 10, 10, 0x0101, SRC, 0x1234);
    CHECK(stored(10, 10, 1) == 0x1234);
}

static void
test_screen(void)
{
    uint16_t line[342];

    /* The overlay plane */
    start(0);
    CMD(0xE202, 0x0177);
    CMD(0x9302, 0x0700);
    show();
    CMD(0xA007, 0, 0, 9, 9, 0x0011, 0);
    CMD(0xA007, 5, 0, 9, 9, 0x8011, 0);
    show();
    CHECK(pixel(0, 0) == 0x11 && pixel(5, 0) == 0x177);
    CMD(0xF201);
    CHECK(HuC6273_Read16(READ_BACK) == 0x177);

    /* The timing registers move the picture; the vertical one from the next
       field on. */
    start(0);
    CMD(0xA007, 0, 0, 0, 0, 0x0011, 0);
    show();
    HuC6273_Write16(H_TIMING, 0x9EBD + 5);
    HuC6273_Write16(V_TIMING, 0x8316 + 3);
    HuC6273_Line(line, 22, 256);
    CHECK(line[5] == 0x11 && line[0] == 0);
    frame();
    HuC6273_Line(line, 25, 256);
    CHECK(line[5] == 0x11);

    /* 320 x 200 */
    start(0);
    CMD(0x9302, 0x0E00);
    HuC6273_Write16(H_TIMING, ((82 + 320) << 7) | 82);
    HuC6273_Write16(V_TIMING, (222 << 7) | 22);
    show();
    for (int i = 0; i < 8; i++)
        CMD(0xA007, 300 + i, 190 + i, 300 + i, 190 + i, 0x10 + i, 0);
    CMD(0xA007, 319, 199, 319, 199, 0x1F, 0);
    CMD(0xA007, 0, 199, 0, 199, 0x1E, 0);
    show();
    for (int i = 0; i < 8; i++) {
        HuC6273_Line(line, 22 + 190 + i, 342);
        for (int x = 0; x < 320; x++)
            CHECK(line[x] == ((x == 300 + i) ? 0x10 + i : 0));
    }
    HuC6273_Line(line, 22 + 199, 342);
    CHECK(line[319] == 0x1F && line[0] == 0x1E && line[320] == 0);
    HuC6273_Line(line, 22 + 200, 342);
    CHECK(line[0] == 0);

    /* Raster hit, and one frame sync in three fields */
    start(0);
    HuC6273_Write16(DISPLAY, 0x0203);
    show();
    HuC6273_Write16(RASTER, 100);
    HuC6273_Write16(INT_CLEAR, 0xFFFF);
    for (int i = 0; i < 100; i++)
        HuC6273_HSync(i * 1365, i);
    CHECK(!(HuC6273_Read16(INT_STATUS) & INT_RHIT));
    HuC6273_HSync(100 * 1365, 100);
    CHECK(HuC6273_Read16(INT_STATUS) & INT_RHIT);
    for (int i = 101; i < 263; i++)
        HuC6273_HSync(i * 1365, i);
    {
        int n = 0;
        for (int i = 0; i < 9; i++) {
            HuC6273_Write16(INT_CLEAR, 0xFFFF);
            frame();
            n += (HuC6273_Read16(INT_STATUS) & INT_FSY) != 0;
        }
        CHECK(n == 3);
    }

    /* Automatic swaps: then nothing is taken until a soft restart. */
    start(0);
    HuC6273_Write16(DISPLAY, 0x0301);
    show();
    CMD(0x9502, 0x000C);
    HuC6273_Write16(CONTROL, 1);
    CMD(0xA007, 0, 0, 9, 9, 0x0021, 0);
    frame();
    CHECK(pixel(0, 0) == 0x21);
    CHECK(HuC6273_Read16(FIFO) == 0);
    CMD(0xA007, 0, 0, 9, 9, 0x0022, 0);
    frame();
    CHECK(pixel(0, 0) != 0x22);
    HuC6273_Write16(CONTROL, 1);
    CHECK(HuC6273_Read16(FIFO) == 32);
    CMD(0xA007, 0, 0, 9, 9, 0x0023, 0);
    frame();
    CHECK(pixel(0, 0) == 0x23);

    /* A hard reset puts the HuC6270 back. */
    HuC6273_Write16(CONTROL, 2);
    CHECK(HuC6273_Read16(MISC) < 0x8000);
    CHECK(HuC6273_Read16(DISPLAY) == 0x1200);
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
    static const uint8_t regs[] = { 0x04, 0x06, 0x08, 0x0A, 0x0C, 0x0E, 0x10, 0x14, 0x16, 0x18, 0x1A, 0x20, 0x22, 0x24, 0x26, 0x28, 0x2C, 0x2E, 0x3C, 0x60, 0x7E };
    uint16_t             line[342];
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
            for (int j = 0; j < 263; j++)
                HuC6273_HSync(now, j);
            HuC6273_Write16(MISC, 0x8000);
            HuC6273_Line(line, (int) (rnd() % 300) - 30, (rnd() & 1) ? 342 : 256);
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
    test_clear();
    test_triangles();
    test_pixels();
    test_memory();
    test_sprites();
    test_screen();
    test_random((argc > 1) ? atoi(argv[1]) : 3000);
    if (!failed)
        printf("OK\n");
    return failed;
}

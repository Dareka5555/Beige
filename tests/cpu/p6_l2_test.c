/* The P6's L2 cache commands, used as the PC-9821Ra's BIOSes use them. */
#include <stdio.h>
#include <string.h>
#include "p6_l2.h"

static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL %d: %s\n", __LINE__, #x); } } while (0)

static p6_l2_t  l2;
static uint64_t d[4], addr, ecc, ctl;

static void
command(uint32_t cmd, unsigned way, uint32_t a, uint64_t data, uint32_t kb)
{
    const p6_l2_regs_t r = { d, &addr, &ecc, &ctl };

    addr = a;
    ctl  = (ctl & ~0x31fULL) | cmd | (way << 8);
    for (int i = 0; i < 4; i++)
        d[i] = data;
    p6_l2_command(&l2, &r, kb);
}

/* Writes a line at one address, and says whether another one reads it back. */
static int
aliases(uint32_t to, uint32_t from, uint64_t data, uint32_t kb)
{
    command(0x1c, 0, to, data, kb);
    command(0x0e, 0, from, 0, kb);
    return d[0] == data && d[1] == data && d[2] == data && d[3] == data;
}

int
main(void)
{
    static const struct {
        uint32_t kb, wrap;
    } sizes[] = { { 128, 0x8000 }, { 256, 0x10000 }, { 512, 0x20000 }, { 1024, 0x40000 }, { 2048, 0x80000 } };

    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        uint32_t a = 0x8000;

        memset(&l2, 0, sizeof(l2));
        CHECK(aliases(0, 0, 0xaaaaaaaaaaaaaaaaULL, sizes[i].kb));
        while (a < 0x200000 && !aliases(a, 0, 0x5555555555555555ULL, sizes[i].kb))
            a <<= 1;
        CHECK(a == sizes[i].wrap);
    }

    /* No cache: nothing comes back. */
    memset(&l2, 0, sizeof(l2));
    CHECK(!aliases(0, 0, 0x1234, 0));

    /* Ways are apart; a line's tag and state come back with it. */
    command(0x1e, 1, 0x00345640, 0x1111, 512);
    command(0x1c, 2, 0x00345640, 0x2222, 512);
    command(0x0e, 1, 0x00005640, 0, 512);
    CHECK(d[3] == 0x1111 && addr == 0x00345640 && ((ctl >> 10) & 0xf) == 0x9);
    command(0x0c, 2, 0x00005640, 0, 512);
    CHECK(d[0] == 0x2222 && addr == 0x00005640);
    command(0x0f, 1, 0x00005640, 0x77, 512);
    CHECK(d[0] == 0x77 && addr == 0x00345640);
    command(0x0e, 3, 0x00005640, 0x77, 512);
    CHECK(d[0] == 0 && addr == 0);

    /* A tag write keeps the data, and one with a data read returns it. */
    command(0x13, 1, 0x00005640, 0x99, 512);
    command(0x0a, 1, 0x00005640, 0x99, 512);
    CHECK(d[2] == 0x1111);

    /* ECC of the caller's own. */
    ctl |= 1 << 18;
    ecc = 0xaa55aa55;
    command(0x1c, 0, 0, 5, 512);
    ecc = 0;
    command(0x0e, 0, 0, 0, 512);
    CHECK(ecc == 0xaa55aa55);
    ctl = 0;

    /* The cache's registers answer in address bits 28:21. */
    l2.reg[3] = 7;
    command(0x02, 0, 3 << 5, 0, 512);
    CHECK((addr >> 21) == 7);
    command(0x03, 0, (2 << 5) | (0x5au << 21) | 0x20800, 0, 512);
    command(0x02, 0, 2 << 5, 0, 512);
    CHECK((addr >> 21) == 0x5a && l2.reg[3] == 7);

    /* The whole cache is cleared line by line. */
    for (uint32_t a = 0; a < 0x20000; a += 32)
        for (unsigned w = 0; w < 4; w++)
            command(0x1c, w, a, 0, 512);
    command(0x0e, 1, 0x00005640, 1, 512);
    CHECK(d[0] == 0);

    printf("P6 L2: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

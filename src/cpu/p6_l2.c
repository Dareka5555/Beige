/*
 * Beige    A flexible PC emulator for classic operating systems.
 *
 *          The P6's L2 cache commands. A BIOS sets the cache up before it
 *          enables it: it reads and writes the cache chips' registers, and
 *          writes lines and reads them back, to see that they hold and at
 *          which address they wrap, which is how it finds the cache's size.
 *          The PC-9821Ra's BIOSes stop with "CACHE ERROR" when that fails.
 *
 *          The commands and the registers' layout are in Intel's Software
 *          Developer's Manual, volume 3, appendix B, and in coreboot's
 *          src/cpu/intel/slot_1/l2_cache.c.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "p6_l2.h"

#define CMD_MASK     0x1fu
#define CMD_REG_READ 0x02u
#define CMD_REG_WRITE 0x03u
#define CMD_READ     0x0cu /* data read with LRU update */
#define CMD_TAG_READ 0x0eu /* tag read with data read */
#define CMD_INQUIRE  0x0fu /* tag inquire */
#define CMD_TAG_WRITE_READ  0x08u /* to 0Bh: tag write with data read, MESI in 1:0 */
#define CMD_TAG_WRITE       0x10u /* to 13h: tag write */
#define CMD_TAG_WRITE_WRITE 0x1cu /* to 1Fh: tag write with data write */

#define CTL_USER_ECC (1u << 18)

static p6_l2_line_t *
p6_l2_find(p6_l2_t *l2, uint16_t set, uint8_t way)
{
    for (int i = 0; i < P6_L2_LINES; i++) {
        if (l2->line[i].valid && (l2->line[i].set == set) && (l2->line[i].way == way))
            return &l2->line[i];
    }
    return NULL;
}

static p6_l2_line_t *
p6_l2_take(p6_l2_t *l2, uint16_t set, uint8_t way)
{
    p6_l2_line_t *line = p6_l2_find(l2, set, way);

    if (!line) {
        line     = &l2->line[l2->next];
        l2->next = (l2->next + 1) % P6_L2_LINES;
        memset(line, 0, sizeof(*line));
        line->valid = 1;
        line->set   = set;
        line->way   = way;
    }
    return line;
}

void
p6_l2_command(p6_l2_t *l2, const p6_l2_regs_t *r, uint32_t size_kb)
{
    const uint32_t ctl  = (uint32_t) *r->ctl;
    const uint32_t cmd  = ctl & CMD_MASK;
    const uint32_t addr = (uint32_t) *r->addr;
    const uint8_t  way  = (ctl >> 8) & 3;
    p6_l2_line_t  *line;
    uint16_t       set;

    if (!size_kb)
        return;

    if ((cmd == CMD_REG_READ) || (cmd == CMD_REG_WRITE)) {
        uint8_t *reg = &l2->reg[(addr >> 5) & 0x1f];

        if (cmd == CMD_REG_WRITE)
            *reg = (addr >> 21) & 0xff;
        else
            *r->addr = (addr & 0x001fffffu) | ((uint32_t) *reg << 21);
        return;
    }

    set = (uint16_t) ((addr >> 5) & (size_kb * (1024 / 32 / 4) - 1));

    switch (cmd & ~3u) {
        case CMD_TAG_WRITE_WRITE:
        case CMD_TAG_WRITE:
            line        = p6_l2_take(l2, set, way);
            line->addr  = addr & ~0x1fu;
            line->state = cmd & 3;
            if ((cmd & ~3u) == CMD_TAG_WRITE_WRITE) {
                memcpy(line->data, r->data, sizeof(line->data));
                if (ctl & CTL_USER_ECC)
                    line->ecc = (uint32_t) *r->ecc;
            }
            break;

        case CMD_TAG_WRITE_READ:
            line        = p6_l2_take(l2, set, way);
            line->addr  = addr & ~0x1fu;
            line->state = cmd & 3;
            memcpy(r->data, line->data, sizeof(line->data));
            break;

        case CMD_READ:
            if (cmd == 0x0d)
                break;
            line = p6_l2_find(l2, set, way);
            if (cmd != CMD_INQUIRE) {
                if (line)
                    memcpy(r->data, line->data, sizeof(line->data));
                else
                    memset(r->data, 0, sizeof(line->data));
                if (ctl & CTL_USER_ECC)
                    *r->ecc = line ? line->ecc : 0;
            }
            if (cmd != CMD_READ)
                *r->addr = line ? line->addr : 0;
            /* The way and the state the cache answers with, 11:10 and 13:12. */
            *r->ctl = (*r->ctl & ~0x3c00ULL) | ((uint32_t) way << 10) | ((uint32_t) (line ? line->state : 0) << 12);
            break;

        default:
            break;
    }
}

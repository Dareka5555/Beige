/*
 * Beige    A flexible PC emulator for classic operating systems.
 *
 *          The P6's L2 cache command registers (MSRs 116h-11Bh, 88h-8Bh).
 */
#ifndef BEIGE_P6_L2_H
#define BEIGE_P6_L2_H

#include <stdint.h>

/* The lines last written by command: enough for a BIOS that writes one and
   reads it back. Any other line reads as 0, as the BIOS leaves them all. */
#define P6_L2_LINES 8

typedef struct p6_l2_line_t {
    uint64_t data[4];
    uint32_t addr;
    uint32_t ecc;
    uint16_t set;
    uint8_t  way;
    uint8_t  state;
    uint8_t  valid;
} p6_l2_line_t;

typedef struct p6_l2_t {
    p6_l2_line_t line[P6_L2_LINES];
    uint8_t      next;
    uint8_t      reg[32]; /* the cache chips' own registers */
} p6_l2_t;

/* The registers a command takes its operands from and answers in. */
typedef struct p6_l2_regs_t {
    uint64_t *data; /* BBL_CR_D0-D3 */
    uint64_t *addr; /* BBL_CR_ADDR */
    uint64_t *ecc;  /* BBL_CR_DECC */
    uint64_t *ctl;  /* BBL_CR_CTL */
} p6_l2_regs_t;

/* Carries out the command in BBL_CR_CTL on a 4-way cache of size_kb KB (0: none). */
extern void p6_l2_command(p6_l2_t *l2, const p6_l2_regs_t *r, uint32_t size_kb);

#endif /*BEIGE_P6_L2_H*/

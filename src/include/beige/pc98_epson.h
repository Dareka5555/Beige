/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the Beige distribution.
 *
 *          The BIOS window of Epson's PC-98 compatibles.
 */
#ifndef EMU_PC98_EPSON_H
#define EMU_PC98_EPSON_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ipl: the two banks of 043Dh, PC98_IPL_WINDOW_SIZE each; the caller's.
 * upper_ram: a 386 board, with RAM at C0000h and D0000h. */
void *pc98_epson_init(const uint8_t *ipl, int upper_ram);
void  pc98_epson_reset(void *priv);
void  pc98_epson_close(void *priv);

#ifdef __cplusplus
}
#endif

#endif /*EMU_PC98_EPSON_H*/

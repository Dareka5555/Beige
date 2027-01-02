/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the Beige distribution.
 *
 *          NEC PC-FXGA: a PC-FX on a card.
 *
 * Authors: Marcos Alves, <xeon4d@gmail.com>
 *
 *          Copyright 2027 Marcos Alves.
 */
#ifndef EMU_PCFXGA_H
#define EMU_PCFXGA_H

#ifdef __cplusplus
extern "C" {
#endif

enum {
    PCFXGA_NONE = 0,
    PCFXGA_DOSV, /* ISA */
    PCFXGA_PC98, /* C-Bus */
    PCFXGA_COUNT
};

extern int pcfxga_type; /* (C) the fitted PC-FXGA */

extern void        pcfxga_reset(void);
extern const char *pcfxga_get_internal_name(int card);
extern int         pcfxga_get_from_internal_name(const char *str);
#ifdef EMU_DEVICE_H
extern const device_t *pcfxga_get_device(int card);

extern const device_t pcfxga_dosv_device;
extern const device_t pcfxga_pc98_device;
#endif

#ifdef __cplusplus
}
#endif

#endif /*EMU_PCFXGA_H*/

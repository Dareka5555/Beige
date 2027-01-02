/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the Beige distribution.
 *
 *          What KING draws on, for the PC-FXGA's core.
 *
 * Authors: Marcos Alves, <xeon4d@gmail.com>
 *
 *          Copyright 2027 Marcos Alves.
 */
#ifndef PCFX_VIDEO_BLIT_H
#define PCFX_VIDEO_BLIT_H

#include <stdint.h>
#include "mednafen/video/surface.h"

extern const uint32_t            internal_pitch;
extern MDFN_Pixel *__restrict__  internal_pix;

extern void pcfx_headless_video_set_interlaced(int on);
extern void pcfx_headless_video_note_field(int odd);
extern int  pcfx_headless_video_field_row(int odd);

#endif /*PCFX_VIDEO_BLIT_H*/

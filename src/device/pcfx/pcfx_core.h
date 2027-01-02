/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the Beige distribution.
 *
 *          Definitions for the PC-FXGA cards' computer.
 *
 * Authors: Marcos Alves, <xeon4d@gmail.com>
 *
 *          Copyright 2027 Marcos Alves.
 */
#ifndef PCFX_CORE_H
#define PCFX_CORE_H

#include <stdint.h>

#define PCFX_CORE_CLOCK   21477273 /* Hz */
#define PCFX_CORE_BIOS    0x100000
#define PCFX_CORE_WIDTH   1024
#define PCFX_CORE_HEIGHT  480
#define PCFX_CORE_SAMPLES 4096     /* stereo, more than a picture's worth */

/* A finished picture, 00RRGGBBh pixels (the top byte is not 0), and the sound
   that went with it. */
typedef struct pcfx_core_frame_t {
    const uint32_t *pixels;
    int             pitch;  /* in pixels */
    int             width;  /* 256 or 1024, both as wide as the screen */
    int             height; /* 240, or 480 when it is interlaced */
    int             samples;
    int16_t         sound[PCFX_CORE_SAMPLES * 2];
} pcfx_core_frame_t;

/* Buttons, for pcfx_core_pads() */
#define PCFX_PAD_I      0x0001
#define PCFX_PAD_II     0x0002
#define PCFX_PAD_III    0x0004
#define PCFX_PAD_IV     0x0008
#define PCFX_PAD_V      0x0010
#define PCFX_PAD_VI     0x0020
#define PCFX_PAD_SELECT 0x0040
#define PCFX_PAD_RUN    0x0080
#define PCFX_PAD_UP     0x0100
#define PCFX_PAD_RIGHT  0x0200
#define PCFX_PAD_DOWN   0x0400
#define PCFX_PAD_LEFT   0x0800

/* What the PC sees of the bus to the card */
typedef struct pcfx_core_bus_t {
    uint8_t data;
    int     ack;
    int     sel;
    int     atn;
    int     rst;     /* since pcfx_core_bus_clear_rst() */
    int     pending; /* bytes the card has not taken yet */
} pcfx_core_bus_t;

/* The card is at this clock: do what the PC has done until then, and return
   the clock to ask again at.  It may wait for the PC to get there.  The
   pcfx_core_bus functions are only for use in here. */
typedef uint64_t (*pcfx_core_host_fn)(uint64_t now, void *priv);

/* There can be only one at a time, and all of it runs on one thread. */
extern int      pcfx_core_init(const uint8_t *bios, int sample_rate, pcfx_core_host_fn sync, void *priv);
extern void     pcfx_core_close(void);
extern void     pcfx_core_reset(void);
extern void     pcfx_core_frame(pcfx_core_frame_t *frame);
extern void     pcfx_core_pads(const uint16_t pads[2]);
extern void     pcfx_core_break(void); /* pcfx_core_frame() returns early */
extern void     pcfx_core_skip(uint64_t clocks);
extern uint64_t pcfx_core_clock(void);
extern uint32_t pcfx_core_pc(void);

extern void pcfx_core_bus_out(int bsy, int cd, int io, int msg);
extern void pcfx_core_bus_req(int on);
extern void pcfx_core_bus_byte(uint8_t val);
extern void pcfx_core_bus_clear_rst(void);
extern void pcfx_core_bus_get(pcfx_core_bus_t *bus);

#endif /*PCFX_CORE_H*/

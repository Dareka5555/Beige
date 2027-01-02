/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the Beige distribution.
 *
 *          NEC PC-FXGA (C-Bus) and PC-FXGA DOS/V (ISA): a PC-FX on a card,
 *          with connectors of its own for a TV, sound and two pads.
 *
 *          It has no CD-ROM drive.  Where a PC-FX has one, the card's SCSI
 *          bus ends at ports of the PC, and NEC's program there answers it as
 *          the drive, with the disc in the PC's own.  What is known of the
 *          ports is what NEC's programs do with them; there are no interrupts,
 *          DMA or memory.  From the base:
 *
 *          +0  read: the data lines, inverted; write: a byte for the card,
 *              which takes it with REQ and ACK on its own
 *          +2  read: 0 ACK, 1 the last byte is not taken yet, 2 RST since
 *              the last clear, 3 SEL, 4 ATN; write: 1 REQ, 5 clear RST
 *          +4  write: 0 BSY, 1 C/D, 2 I/O, 3 MSG, 4 reset the card,
 *              5 (C-Bus) bytes come faster than the card takes them
 *          +6, +8  write: which way the data lines go
 *          +3, +5, +7  a second way to the card, to its BIOS
 *          +A  (ISA) a delay: write a count, bit 0 is set when it is over
 *          +C  (ISA) 1 while the program runs, if it is told so
 *
 *          The HuC6273, the 3D chip on the cards, is not there yet, nor is
 *          the second way.
 *
 *          The card runs on a thread of its own, never ahead of the PC: what
 *          the PC writes is queued with its time, and a read waits for the
 *          card to get there.
 *
 * Authors: Marcos Alves, <xeon4d@gmail.com>
 *
 *          Copyright 2027 Marcos Alves.
 */
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#define HAVE_STDARG_H
#include <beige/beige.h>
#include "cpu.h"
#include <beige/device.h>
#include <beige/gameport.h>
#include <beige/io.h>
#include <beige/keyboard.h>
#include <beige/machine.h>
#include <beige/pcfxga.h>
#include <beige/plat_unused.h>
#include <beige/mem.h>
#include <beige/rom.h>
#include <beige/sound.h>
#include <beige/thread.h>
#include <beige/timer.h>
#include <beige/video.h>
#include "pcfx/pcfx_core.h"

#define PCFXGA_BIOS    "roms/video/pcfxga/pcfxga.rom"

#define FXGA_TICK      1000 /* us */
#define FXGA_QUEUE     8192 /* a power of 2 */
#define FXGA_RING      8192 /* samples, a power of 2 */
#define FXGA_PRIME     1100 /* samples kept back: a picture's worth, and more */
#define FXGA_TV_W      640
#define FXGA_TV_H      480

/* How long a poll may see what an earlier one saw, in the card's clocks */
#define FXGA_STALE     430  /* 20 us */
#define FXGA_IDLE      5375 /* 250 us while the bus is free: a selection is all that can come */
#define FXGA_BUSY      2150 /* but not for 100 us after a write */

/* Status, +2 */
#define FXGA_ST_ACK     0x01
#define FXGA_ST_PENDING 0x02
#define FXGA_ST_RST     0x04
#define FXGA_ST_SEL     0x08
#define FXGA_ST_ATN     0x10

/* Lines, +4 */
#define FXGA_BSY        0x01
#define FXGA_CD         0x02
#define FXGA_IO         0x04
#define FXGA_MSG        0x08
#define FXGA_RESET      0x10
#define FXGA_FIFO       0x20

#define FXGA_EV_RESET   0xff /* a queued reset of the whole card */

typedef struct fxga_event_t {
    uint64_t when;
    uint8_t  reg;
    uint8_t  val;
} fxga_event_t;

typedef struct pcfxga_t {
    uint8_t *bios;
    uint16_t base;
    int      dosv;
    int      numpad;

    /* The PC's side */
    pc_timer_t timer;
    uint64_t   us;         /* of the card's time at the timer's next end */
    uint64_t   last_sync;
    uint64_t   last_write;
    uint64_t   delay_end;
    int        warned;
    int        lines;      /* the last written to +4, -1 for none */
    monitor_t *tv;
    void      *sound;
    int        sound_on;
    int32_t    last_sample[2];

    /* Between the two */
    thread_t        *thread;
    event_t         *wake;
    event_t         *reached;
    mutex_t         *picture_mutex;
    atomic_int       quit;
    atomic_int       asleep;
    atomic_int       waiting;
    atomic_int       status; /* +2, and the data lines in bits 8 to 15 */
    atomic_ullong    target; /* the card may run to here */
    atomic_ullong    done;   /* and has run to here */
    atomic_uint      queue_in;
    atomic_uint      queue_out;
    atomic_uint      ring_in;
    atomic_uint      ring_out;
    atomic_int       picture_new;
    atomic_int       pad[2];
    fxga_event_t     queue[FXGA_QUEUE];
    int16_t          ring[FXGA_RING][2];
    uint32_t         picture[FXGA_TV_W * FXGA_TV_H];

    /* The card's side */
    pcfx_core_frame_t frame;
    int               held;  /* in reset */
    int               restart;
    int               fifo;
    uint16_t          pads[2];
} pcfxga_t;

int pcfxga_type = PCFXGA_NONE;

static int pcfxga_do_log = 0;

static void
pcfxga_log(const char *fmt, ...)
{
    va_list ap;

    if (pcfxga_do_log) {
        va_start(ap, fmt);
        pclog_ex(fmt, ap);
        va_end(ap);
    }
}

/* ---- The card's thread ---- */

static void
fxga_apply(pcfxga_t *dev, const fxga_event_t *ev)
{
    switch (ev->reg) {
        case 0:
            pcfx_core_bus_byte(ev->val);
            break;
        case 2:
            pcfx_core_bus_req((ev->val >> 1) & 1);
            if (ev->val & 0x20)
                pcfx_core_bus_clear_rst();
            break;
        case 4:
            dev->fifo = !!(ev->val & FXGA_FIFO);
            if (ev->val & FXGA_RESET)
                dev->held = 1;
            else if (dev->held) {
                dev->held    = 0;
                dev->restart = 1;
            }
            pcfx_core_bus_out(ev->val & FXGA_BSY, ev->val & FXGA_CD, ev->val & FXGA_IO, ev->val & FXGA_MSG);
            break;
        case FXGA_EV_RESET:
            pcfx_core_bus_req(0);
            pcfx_core_bus_out(0, 0, 0, 0);
            dev->fifo    = 0;
            dev->held    = 0;
            dev->restart = 1;
            break;
        default:
            break;
    }
}

static void
fxga_publish(pcfxga_t *dev)
{
    pcfx_core_bus_t bus;
    int             status = 0;

    pcfx_core_bus_get(&bus);
    /* With the card behind, it is not done before the last byte is taken. */
    if (bus.ack || (dev->fifo && (bus.pending > 0)))
        status |= FXGA_ST_ACK;
    if (bus.pending > 0)
        status |= FXGA_ST_PENDING;
    if (bus.rst)
        status |= FXGA_ST_RST;
    if (bus.sel)
        status |= FXGA_ST_SEL;
    if (bus.atn)
        status |= FXGA_ST_ATN;
    atomic_store(&dev->status, status | (bus.data << 8));
}

static void
fxga_wait_for_pc(pcfxga_t *dev, uint64_t now)
{
    for (int i = 0; i < 400; i++) {
        if ((atomic_load(&dev->target) > now) || atomic_load(&dev->quit))
            return;
        thread_pause();
    }

    atomic_store(&dev->asleep, 1);
    if ((atomic_load(&dev->target) <= now) && !atomic_load(&dev->quit))
        thread_wait_event(dev->wake, 10);
    thread_reset_event(dev->wake);
    atomic_store(&dev->asleep, 0);
}

static uint64_t
fxga_sync(uint64_t now, void *priv)
{
    pcfxga_t *dev = (pcfxga_t *) priv;

    while (!atomic_load(&dev->quit)) {
        /* In this order: what is in the queue for a time up to the target is
           in it before the target is that far. */
        const uint64_t target = atomic_load(&dev->target);
        unsigned       out    = atomic_load(&dev->queue_out);
        uint64_t       next   = target;

        fxga_publish(dev);
        while (out != atomic_load(&dev->queue_in)) {
            const fxga_event_t *ev = &dev->queue[out % FXGA_QUEUE];

            if (ev->when > now) {
                if (ev->when < next)
                    next = ev->when;
                break;
            }
            fxga_apply(dev, ev);
            fxga_publish(dev);
            atomic_store(&dev->queue_out, ++out);
        }
        atomic_store(&dev->done, now);
        if (atomic_load(&dev->waiting))
            thread_set_event(dev->reached);

        if (dev->held || dev->restart)
            break;
        if (next > now)
            return next;
        fxga_wait_for_pc(dev, now);
    }

    pcfx_core_break();
    return now + 1;
}

/* The picture as a TV shows it: as wide whatever the dot clock is. */
static void
fxga_scale(uint32_t *out, const uint32_t *in, int width)
{
    /* Each pixel of the TV covers width / 640 of the card's. */
    for (int x = 0; x < FXGA_TV_W; x++) {
        const int from = x * width;
        const int to   = from + width;
        uint32_t  r    = 0;
        uint32_t  g    = 0;
        uint32_t  b    = 0;

        for (int i = from / FXGA_TV_W; (i * FXGA_TV_W) < to; i++) {
            const int start = MAX(from, i * FXGA_TV_W);
            const int end   = MIN(to, (i + 1) * FXGA_TV_W);
            const int part  = end - start;

            r += ((in[i] >> 16) & 0xff) * part;
            g += ((in[i] >> 8) & 0xff) * part;
            b += (in[i] & 0xff) * part;
        }
        out[x] = ((r / width) << 16) | ((g / width) << 8) | (b / width);
    }
}

static void
fxga_put_frame(pcfxga_t *dev)
{
    const pcfx_core_frame_t *frame = &dev->frame;
    unsigned                 in    = atomic_load(&dev->ring_in);

    for (int i = 0; i < frame->samples; i++) {
        if ((in - atomic_load(&dev->ring_out)) >= FXGA_RING)
            break;
        dev->ring[in % FXGA_RING][0] = frame->sound[i * 2];
        dev->ring[in % FXGA_RING][1] = frame->sound[(i * 2) + 1];
        in++;
    }
    atomic_store(&dev->ring_in, in);

    thread_wait_mutex(dev->picture_mutex);
    for (int y = 0; y < FXGA_TV_H; y++) {
        uint32_t *out = &dev->picture[y * FXGA_TV_W];

        if ((frame->height < FXGA_TV_H) && (y & 1))
            memcpy(out, out - FXGA_TV_W, FXGA_TV_W * sizeof(uint32_t));
        else
            fxga_scale(out, &frame->pixels[(frame->height < FXGA_TV_H ? y / 2 : y) * frame->pitch], frame->width);
    }
    atomic_store(&dev->picture_new, 1);
    thread_release_mutex(dev->picture_mutex);
}

static void
fxga_thread(void *priv)
{
    pcfxga_t *dev = (pcfxga_t *) priv;

    if (!pcfx_core_init(dev->bios, SOUND_FREQ, fxga_sync, dev)) {
        pclog("PC-FXGA: no memory for the card\n");
        atomic_store(&dev->quit, 1);
        return;
    }

    while (!atomic_load(&dev->quit)) {
        if (dev->held) {
            /* Time goes by for the bus alone. */
            const uint64_t now    = pcfx_core_clock();
            uint64_t       target = atomic_load(&dev->target);

            const unsigned out    = atomic_load(&dev->queue_out);

            if ((out != atomic_load(&dev->queue_in)) && (dev->queue[out % FXGA_QUEUE].when < target))
                target = MAX(now, dev->queue[out % FXGA_QUEUE].when);
            if (target > now)
                pcfx_core_skip(target - now);
            else if (out == atomic_load(&dev->queue_in))
                fxga_wait_for_pc(dev, now);
            (void) fxga_sync(pcfx_core_clock(), dev);
            continue;
        }
        if (dev->restart) {
            pcfxga_log("PC-FXGA: the card is reset\n");
            dev->restart = 0;
            pcfx_core_reset();
        }

        for (int i = 0; i < 2; i++)
            dev->pads[i] = (uint16_t) atomic_load(&dev->pad[i]);
        pcfx_core_pads(dev->pads);
        pcfx_core_frame(&dev->frame);
        fxga_put_frame(dev);
    }

    pcfx_core_close();
}

/* ---- The PC's side ---- */

static double
fxga_tsc_per_clock(void)
{
    return ((double) TIMER_USEC / 4294967296.0) * (1000000.0 / PCFX_CORE_CLOCK);
}

/* The card's clock at this moment of the PC's */
static uint64_t
fxga_now(pcfxga_t *dev)
{
    const uint64_t end  = (dev->us * PCFX_CORE_CLOCK) / 1000000;
    const int64_t  left = (int64_t) ((double) (int64_t) (timer_get_ts_int(&dev->timer) - tsc) / fxga_tsc_per_clock());

    return (left >= (int64_t) end) ? 0 : (end - left);
}

static void
fxga_run_to(pcfxga_t *dev, uint64_t when)
{
    if (when > atomic_load(&dev->target))
        atomic_store(&dev->target, when);
    if (atomic_load(&dev->asleep))
        thread_set_event(dev->wake);
}

static int
fxga_there(pcfxga_t *dev, uint64_t when)
{
    return atomic_load(&dev->quit) || ((atomic_load(&dev->done) >= when)
                                       && (atomic_load(&dev->queue_in) == atomic_load(&dev->queue_out)));
}

static void
fxga_wait(pcfxga_t *dev, uint64_t when)
{
    fxga_run_to(dev, when);
    for (int i = 0; i < 2000; i++) {
        if (fxga_there(dev, when))
            return;
        thread_pause();
    }
    while (!fxga_there(dev, when)) {
        atomic_store(&dev->waiting, 1);
        if (atomic_load(&dev->asleep))
            thread_set_event(dev->wake);
        if (!fxga_there(dev, when))
            thread_wait_event(dev->reached, 1);
        thread_reset_event(dev->reached);
        atomic_store(&dev->waiting, 0);
    }
}

static void
fxga_queue(pcfxga_t *dev, uint8_t reg, uint8_t val)
{
    const uint64_t now = fxga_now(dev);
    const unsigned in  = atomic_load(&dev->queue_in);

    if ((in - atomic_load(&dev->queue_out)) >= FXGA_QUEUE)
        fxga_wait(dev, now);
    if (atomic_load(&dev->quit))
        return;

    dev->queue[in % FXGA_QUEUE] = (fxga_event_t) { .when = now, .reg = reg, .val = val };
    atomic_store(&dev->queue_in, in + 1);
    fxga_run_to(dev, now);
    dev->last_write = now;
}

static uint8_t
pcfxga_in(uint16_t port, void *priv)
{
    pcfxga_t      *dev = (pcfxga_t *) priv;
    const uint8_t  reg = (port - dev->base) & 0x0f;
    const uint64_t now = fxga_now(dev);
    uint8_t        ret = 0xff;

    switch (reg) {
        case 0:
        case 2:
            /* A program that waits for the card does nothing else: unless
               something is under way, not each poll has to be exact. */
            if (((now - dev->last_write) < FXGA_BUSY) || ((now - dev->last_sync) >= ((dev->lines & FXGA_BSY) ? FXGA_STALE : FXGA_IDLE))) {
                fxga_wait(dev, now);
                dev->last_sync = now;
            }
            ret = (reg == 0) ? (uint8_t) ~(atomic_load(&dev->status) >> 8) : (uint8_t) atomic_load(&dev->status);
            break;
        case 7:
            /* The card's BIOS has nothing to say. */
            ret = 0x02;
            break;
        case 10:
            if (dev->dosv)
                ret = (now >= dev->delay_end) ? 0x01 : 0x00;
            break;
        default:
            break;
    }

    if (pcfxga_do_log > 1)
        pcfxga_log("PC-FXGA: %04X:%08X in  +%X = %02X at %llu\n", CS, cpu_state.pc, reg, ret, (unsigned long long) now);
    return ret;
}

static void
pcfxga_out(uint16_t port, uint8_t val, void *priv)
{
    pcfxga_t     *dev = (pcfxga_t *) priv;
    const uint8_t reg = (port - dev->base) & 0x0f;

    if (pcfxga_do_log > 1)
        pcfxga_log("PC-FXGA: %04X:%08X out +%X = %02X at %llu\n", CS, cpu_state.pc, reg, val, (unsigned long long) fxga_now(dev));

    switch (reg) {
        case 4:
            /* NEC's program sets the lines again and again while it waits. */
            if (val == dev->lines)
                break;
            dev->lines = val;
            fxga_queue(dev, reg, val);
            break;
        case 0:
        case 2:
            fxga_queue(dev, reg, val);
            break;
        case 5:
            if (!dev->warned) {
                dev->warned = 1;
                pclog("PC-FXGA: a program sends to the card's BIOS, which is not emulated\n");
            }
            break;
        case 10:
            /* NEC's program takes a count for 0.57 us; it writes 168 for each 100 us. */
            dev->delay_end = fxga_now(dev) + (val * 12ULL);
            break;
        default:
            break;
    }
}

static void
fxga_draw(pcfxga_t *dev)
{
    monitor_t *mon = dev->tv;

    if (!atomic_exchange(&dev->picture_new, 0))
        return;

    video_wait_for_buffer_monitor(mon);
    thread_wait_mutex(dev->picture_mutex);
    for (int y = 0; y < FXGA_TV_H; y++)
        memcpy(mon->target_buffer->line[y], &dev->picture[y * FXGA_TV_W], FXGA_TV_W * sizeof(uint32_t));
    thread_release_mutex(dev->picture_mutex);

    if ((mon->mon_xsize != FXGA_TV_W) || (mon->mon_ysize != FXGA_TV_H) || video_force_resize_get_monitor(mon)) {
        mon->mon_xsize = FXGA_TV_W;
        mon->mon_ysize = FXGA_TV_H;
        set_screen_size_monitor(mon->mon_xsize, mon->mon_ysize, mon);
        if (video_force_resize_get_monitor(mon))
            video_force_resize_set_monitor(0, mon);
    }
    video_blit_memtoscreen_monitor(0, 0, FXGA_TV_W, FXGA_TV_H, mon);

    mon->mon_res_x = FXGA_TV_W;
    mon->mon_res_y = FXGA_TV_H;
    mon->mon_bpp   = 24;
}

/* The card's two pads: the PC's joysticks, and for the first one the keypad as
   well, which the PC sees too. */
static void
fxga_pads(pcfxga_t *dev)
{
    static const uint16_t buttons[8] = { PCFX_PAD_I, PCFX_PAD_II, PCFX_PAD_III, PCFX_PAD_RUN,
                                         PCFX_PAD_IV, PCFX_PAD_V, PCFX_PAD_VI, PCFX_PAD_SELECT };
    static const struct {
        uint16_t key;
        uint16_t button;
    } keys[] = {
        { 0x048, PCFX_PAD_UP }, { 0x050, PCFX_PAD_DOWN }, { 0x04b, PCFX_PAD_LEFT }, { 0x04d, PCFX_PAD_RIGHT },
        { 0x053, PCFX_PAD_I },  { 0x052, PCFX_PAD_II },   { 0x04f, PCFX_PAD_III },  { 0x051, PCFX_PAD_IV },
        { 0x047, PCFX_PAD_V },  { 0x049, PCFX_PAD_VI },   { 0x04e, PCFX_PAD_RUN },  { 0x04a, PCFX_PAD_SELECT }
    };

    for (int pad = 0; pad < 2; pad++) {
        uint16_t pressed = 0;

        if (joystick_type[0] && JOYSTICK_PRESENT(0, pad)) {
            const joystick_state_t *joy = &joystick_state[0][pad];

            if (joy->axis[0] < -16383)
                pressed |= PCFX_PAD_LEFT;
            else if (joy->axis[0] > 16383)
                pressed |= PCFX_PAD_RIGHT;
            if (joy->axis[1] < -16383)
                pressed |= PCFX_PAD_UP;
            else if (joy->axis[1] > 16383)
                pressed |= PCFX_PAD_DOWN;
            for (int i = 0; i < 8; i++) {
                if (joy->button[i])
                    pressed |= buttons[i];
            }
        }
        if ((pad == 0) && dev->numpad) {
            for (size_t i = 0; i < (sizeof(keys) / sizeof(keys[0])); i++) {
                if (keyboard_recv(keys[i].key))
                    pressed |= keys[i].button;
            }
        }
        atomic_store(&dev->pad[pad], pressed);
    }
}

static void
fxga_tick(void *priv)
{
    pcfxga_t *dev = (pcfxga_t *) priv;
    /* The card gets to where the PC was at the last tick, so that it is never
       more than one behind; then it may go on to this one. */
    const uint64_t last = atomic_load(&dev->target);

    fxga_wait(dev, last);
    fxga_pads(dev);
    fxga_run_to(dev, (dev->us * PCFX_CORE_CLOCK) / 1000000);
    dev->us += FXGA_TICK;
    timer_advance_u64(&dev->timer, FXGA_TICK * TIMER_USEC);
    fxga_draw(dev);
}

static void
fxga_sound(int32_t *buffer, uint16_t len, void *priv)
{
    pcfxga_t *dev = (pcfxga_t *) priv;
    unsigned  out = atomic_load(&dev->ring_out);

    for (int i = 0; i < len; i++) {
        const unsigned have = atomic_load(&dev->ring_in) - out;

        if (!dev->sound_on && (have >= FXGA_PRIME))
            dev->sound_on = 1;
        if (have == 0)
            dev->sound_on = 0;
        if (dev->sound_on) {
            dev->last_sample[0] = dev->ring[out % FXGA_RING][0];
            dev->last_sample[1] = dev->ring[out % FXGA_RING][1];
            out++;
        }
        buffer[i * 2] += dev->last_sample[0];
        buffer[(i * 2) + 1] += dev->last_sample[1];
    }
    atomic_store(&dev->ring_out, out);
}

static void
pcfxga_dev_reset(void *priv)
{
    pcfxga_t *dev = (pcfxga_t *) priv;

    dev->lines = -1;
    fxga_queue(dev, FXGA_EV_RESET, 0);
}

static void
pcfxga_close(void *priv)
{
    pcfxga_t *dev = (pcfxga_t *) priv;

    sound_cd_direct = 0;
    atomic_store(&dev->quit, 1);
    if (dev->thread != NULL) {
        thread_set_event(dev->wake);
        thread_wait(dev->thread);
    }
    if (dev->wake != NULL)
        thread_destroy_event(dev->wake);
    if (dev->reached != NULL)
        thread_destroy_event(dev->reached);
    if (dev->picture_mutex != NULL)
        thread_close_mutex(dev->picture_mutex);
    if (dev->tv != NULL)
        video_monitor_close(dev->tv);
    free(dev->bios);
    free(dev);
}

static void *
pcfxga_init(const device_t *info)
{
    pcfxga_t *dev = (pcfxga_t *) calloc(1, sizeof(pcfxga_t));
    FILE     *fp  = rom_fopen(PCFXGA_BIOS, "rb");

    dev->bios = (uint8_t *) calloc(1, PCFX_CORE_BIOS);
    if ((fp == NULL) || (fread(dev->bios, 1, PCFX_CORE_BIOS, fp) != PCFX_CORE_BIOS))
        pclog("PC-FXGA: cannot read %s\n", PCFXGA_BIOS);
    if (fp != NULL)
        fclose(fp);

    if (getenv("BEIGE_PCFXGA_LOG") != NULL)
        pcfxga_do_log = atoi(getenv("BEIGE_PCFXGA_LOG"));

    dev->dosv      = !!(info->flags & DEVICE_ISA);
    dev->base      = dev->dosv ? device_get_config_hex16("base") : 0x09b0;
    dev->numpad    = device_get_config_int("numpad");
    dev->last_sync = 0;

    /* The card's CD audio input */
    sound_cd_direct = device_get_config_int("cd_audio");

    dev->lines     = -1;

    dev->tv = video_monitor_create_named(VIDEO_MONITOR_VIDEO, "PC-FXGA TV");
    video_monitor_set_name(dev->tv, "TV on the PC-FXGA");
    video_inform_card(NULL, NULL, VIDEO_FLAG_TYPE_SPECIAL, dev->tv);

    dev->wake          = thread_create_event();
    dev->reached       = thread_create_event();
    dev->picture_mutex = thread_create_mutex();
    dev->us            = FXGA_TICK;
    timer_add(&dev->timer, fxga_tick, dev, 0);
    timer_set_delay_u64(&dev->timer, FXGA_TICK * TIMER_USEC);
    dev->thread = thread_create(fxga_thread, dev);
    dev->sound  = sound_source_add_stream(I_NORMAL, fxga_sound, dev);
    sound_source_set_label(dev->sound, "PC-FXGA");

    io_sethandler(dev->base, dev->dosv ? 0x000e : 0x0009, pcfxga_in, NULL, NULL, pcfxga_out, NULL, NULL, dev);

    return dev;
}

static int
pcfxga_available(void)
{
    return rom_present(PCFXGA_BIOS);
}

// clang-format off
#define PCFXGA_CONFIG_COMMON                                                                     \
    {                                                                                            \
        .name           = "numpad",                                                              \
        .description    = "Numeric keypad as pad 1 (8 4 6 2, . 0 1 3 7 9 = I to VI, + = RUN, - = SELECT)", \
        .type           = CONFIG_BINARY,                                                         \
        .default_string = NULL,                                                                  \
        .default_int    = 1,                                                                     \
        .file_filter    = NULL,                                                                  \
        .spinner        = { 0 },                                                                 \
        .selection      = { { 0 } },                                                             \
        .bios           = { { 0 } }                                                              \
    },                                                                                           \
    {                                                                                            \
        .name           = "cd_audio",                                                            \
        .description    = "CD-ROM drive's audio cable on this card, not on the sound card",       \
        .type           = CONFIG_BINARY,                                                         \
        .default_string = NULL,                                                                  \
        .default_int    = 1,                                                                     \
        .file_filter    = NULL,                                                                  \
        .spinner        = { 0 },                                                                 \
        .selection      = { { 0 } },                                                             \
        .bios           = { { 0 } }                                                              \
    }

static const device_config_t pcfxga_dosv_config[] = {
    {
        .name           = "base",
        .description    = "Address",
        .type           = CONFIG_HEX16,
        .default_string = NULL,
        .default_int    = 0x300,
        .file_filter    = NULL,
        .spinner        = { 0 },
        .selection      = {
            { .description = "220H", .value = 0x220 },
            { .description = "230H", .value = 0x230 },
            { .description = "240H", .value = 0x240 },
            { .description = "250H", .value = 0x250 },
            { .description = "260H", .value = 0x260 },
            { .description = "280H", .value = 0x280 },
            { .description = "290H", .value = 0x290 },
            { .description = "2A0H", .value = 0x2a0 },
            { .description = "300H", .value = 0x300 },
            { .description = "310H", .value = 0x310 },
            { .description = "330H", .value = 0x330 },
            { .description = "340H", .value = 0x340 },
            { .description = "350H", .value = 0x350 },
            { .description = "3E0H", .value = 0x3e0 },
            { .description = ""                     }
        },
        .bios           = { { 0 } }
    },
    PCFXGA_CONFIG_COMMON,
    { .name = "", .description = "", .type = CONFIG_END }
};

static const device_config_t pcfxga_pc98_config[] = {
    PCFXGA_CONFIG_COMMON,
    { .name = "", .description = "", .type = CONFIG_END }
};
// clang-format on

const device_t pcfxga_dosv_device = {
    .name          = "NEC PC-FXGA DOS/V",
    .internal_name = "pcfxga_dosv",
    .flags         = DEVICE_ISA,
    .local         = 0,
    .init          = pcfxga_init,
    .close         = pcfxga_close,
    .reset         = pcfxga_dev_reset,
    .available     = pcfxga_available,
    .speed_changed = NULL,
    .force_redraw  = NULL,
    .config        = pcfxga_dosv_config
};

const device_t pcfxga_pc98_device = {
    .name          = "NEC PC-FXGA",
    .internal_name = "pcfxga",
    .flags         = DEVICE_CBUS,
    .local         = 0,
    .init          = pcfxga_init,
    .close         = pcfxga_close,
    .reset         = pcfxga_dev_reset,
    .available     = pcfxga_available,
    .speed_changed = NULL,
    .force_redraw  = NULL,
    .config        = pcfxga_pc98_config
};

static const device_t *const cards[PCFXGA_COUNT] = { &device_none, &pcfxga_dosv_device, &pcfxga_pc98_device };

void
pcfxga_reset(void)
{
    if ((pcfxga_type > PCFXGA_NONE) && (pcfxga_type < PCFXGA_COUNT) && device_is_valid(cards[pcfxga_type], machine))
        device_add(cards[pcfxga_type]);
}

const device_t *
pcfxga_get_device(int card)
{
    return cards[card];
}

const char *
pcfxga_get_internal_name(int card)
{
    return device_get_internal_name(cards[card]);
}

int
pcfxga_get_from_internal_name(const char *str)
{
    for (int c = 0; c < PCFXGA_COUNT; c++) {
        if (!strcmp(cards[c]->internal_name, str))
            return c;
    }

    return PCFXGA_NONE;
}

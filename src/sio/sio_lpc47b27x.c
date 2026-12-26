/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the Beige distribution.
 *
 *          Implementation of the SMSC LPC47B27x LPC Super I/O
 *          (LPC47B27x data sheet, Rev. 04-17-07): configuration at
 *          02Eh/02Fh or 04Eh/04Fh (SYSOPT strap, see
 *          LPC47B27X_CFG_4E; CR26/CR27 can relocate it),
 *          entered with 55h and left with AAh, device ID 51h (CR20).
 *          Logical devices: FDC (0), parallel port (3), serial ports
 *          1 and 2 (4, 5), keyboard controller (7), game port (9),
 *          PME runtime registers (0Ah) and MPU-401 MIDI (0Bh).
 *          Logical devices 1, 2, 6 and 8 are reserved.
 *
 *          Most logical devices power up inactive with a 0000h base
 *          and no IRQ; only the FDC (03F0h, IRQ 6, DMA 2) and the
 *          MPU-401 (0330h, IRQ 5) have defaults. The BIOS is expected
 *          to program and activate everything it uses, the keyboard
 *          controller's IRQs (CR70/CR72, default 0) included. Each
 *          Activate bit (CR30) is linked to its Power Control bit
 *          (CR22): setting or clearing one sets or clears the other.
 *
 *          The legacy devices are Beige's own FDC, UARTs, parallel
 *          port, KBC (AMI firmware), game port and MPU-401 core.
 *          The PME runtime registers implement data sheet
 *          defaults, write-1-to-clear and source-cleared status,
 *          reserved-bit masks, Device Disable, Force Disk
 *          Change, FIFO/data-rate shadows, the watchdog and
 *          keyboard/mouse/specific-key wake status. Stored
 *          only: GPIO pins and alternate-function muxing, fan
 *          PWM/tachometer, LED outputs, the nIO_PME/nIO_SMI pin
 *          routing (board-specific), CLOCKI32/FDC_PP, the
 *          serial port 2 IR (CIrCC) block and the KBC KRST_GA20
 *          bits (P12 polarity, K/M isolation and latch,
 *          KRESET/Gate A20 and Port 92 selection). The VTR
 *          power domain is approximated by the machine reset,
 *          except that a soft reset keeps the serial port 2
 *          Activate and CR22 bits 5/7 as the data sheet says.
 *          There is no hardware monitor (voltage/temperature ADC)
 *          in this chip.
 *
 * Authors: Beige contributors.
 *
 *          Copyright 2026 Beige contributors.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#define HAVE_STDARG_H
#include <beige/beige.h>
#include <beige/device.h>
#include <beige/io.h>
#include <beige/timer.h>
#include <beige/fdc.h>
#include <beige/gameport.h>
#include <beige/keyboard.h>
#include <beige/lpt.h>
#include <beige/plat_unused.h>
#include <beige/serial.h>
#include <beige/sio.h>
#include <beige/snd_mpu401.h>
#include <beige/pic.h>
#include "cpu.h"

#ifdef ENABLE_LPC47B27X_LOG
int lpc47b27x_do_log = ENABLE_LPC47B27X_LOG;

static void
lpc47b27x_log(const char *fmt, ...)
{
    va_list ap;

    if (lpc47b27x_do_log) {
        va_start(ap, fmt);
        pclog_ex(fmt, ap);
        va_end(ap);
    }
}
#else
#    define lpc47b27x_log(fmt, ...)
#endif

enum {
    LD_FDC  = 0x00,
    LD_LPT  = 0x03,
    LD_SP1  = 0x04,
    LD_SP2  = 0x05,
    LD_KBC  = 0x07,
    LD_GAME = 0x09,
    LD_PME  = 0x0a,
    LD_MIDI = 0x0b,
    LD_NUM  = 0x0c
};

/* CR22 Power Control bit for each logical device, -1 for none (the
   keyboard controller has no Power Control bit). */
static const int8_t pwr_bit[LD_NUM] = {
    0, -1, -1, 3, 4, 5, -1, -1, -1, 2, 7, 6
};

typedef struct lpc47b27x_t {
    uint8_t  cur_reg;
    uint8_t  config_mode;
    uint8_t  regs[0x30];            /* global configuration registers */
    uint8_t  ld_regs[LD_NUM][256];  /* per-logical-device registers */
    uint8_t  pme_regs[0x60];        /* LD 0Ah runtime register file */

    uint16_t cfg_base;
    uint16_t uart_base[2];
    uint16_t kbc_base;
    uint16_t pme_base;
    int      pme_mapped;

    fdc_t    *fdc;
    serial_t *uart[2];
    lpt_t    *lpt;
    void     *kbc;
    void     *gameport;
    mpu_t    *mpu;
    int       kbc_always;
    int       cfg_4e;
    pc_timer_t wdt_timer;
    uint8_t   wdt_irq_state;
    uint8_t   mpu_irq;
} lpc47b27x_t;

static void    lpc47b27x_write(uint16_t port, uint8_t val, void *priv);
static uint8_t lpc47b27x_read(uint16_t port, void *priv);

static uint16_t
make_port(const lpc47b27x_t *dev, const uint8_t ld)
{
    return (uint16_t) ((dev->ld_regs[ld][0x60] << 8) | dev->ld_regs[ld][0x61]);
}

static int
ld_active(const lpc47b27x_t *dev, const uint8_t ld)
{
    return !!(dev->ld_regs[ld][0x30] & 0x01);
}

/* Device Disable (PME runtime +22h) overrides Activate for the
   FDC, MPU-401, both UARTs and the parallel port. */
/* CR24 bit 6: 16-bit address qualification; clear limits
   logical device bases to 12 bits (data sheet Table 65). */
static uint16_t
base_limit(const lpc47b27x_t *dev, const uint16_t limit12)
{
    return (dev->regs[0x24] & 0x40) ? (uint16_t) (limit12 | 0xf000)
                                    : limit12;
}

static int
ld_enabled(const lpc47b27x_t *dev, const uint8_t ld)
{
    static const int8_t disable_bit[LD_NUM] = {
        3, -1, -1, 7, 6, 5, -1, -1, -1, -1, -1, 4
    };

    if (!ld_active(dev, ld))
        return 0;
    return (disable_bit[ld] < 0) ||
           !(dev->pme_regs[0x22] & (1 << disable_bit[ld]));
}

static void
lpc47b27x_fdc_handler(lpc47b27x_t *dev)
{
    const uint16_t base = make_port(dev, LD_FDC) & 0xfff8;

    fdc_remove(dev->fdc);
    if (ld_enabled(dev, LD_FDC) && (base >= 0x0100) && (base <= base_limit(dev, 0x0ff8)))
        fdc_set_base(dev->fdc, base);
    /* CR70 = 0 selects no interrupt, CR74 = 0 is reserved and
       4-7 select no DMA (data sheet Tables 66 and 67). The FDC
       core has no no-DMA value, so an invalid selection keeps
       channel 2 while the power-down gate below stops transfers
       for an inactive device. */
    {
        const uint8_t irq = dev->ld_regs[LD_FDC][0x70] & 0x0f;
        const uint8_t dma = dev->ld_regs[LD_FDC][0x74] & 0x07;

        fdc_set_irq(dev->fdc, (ld_enabled(dev, LD_FDC) && irq) ? irq : 0xff);
        if ((dma >= 1) && (dma <= 3))
            fdc_set_dma_ch(dev->fdc, dma);
    }
    fdc_set_power_down(dev->fdc, !ld_enabled(dev, LD_FDC));
}

static void
lpc47b27x_lpt_handler(lpc47b27x_t *dev)
{
    uint16_t       base = 0x0000;
    uint16_t       mask = 0xfffc;
    uint8_t        irq  = dev->ld_regs[LD_LPT][0x70] & 0x0f;
    uint8_t        dma  = dev->ld_regs[LD_LPT][0x74] & 0x07;
    const uint8_t  mode = dev->ld_regs[LD_LPT][0xf0] & 0x07;
    static const uint8_t irq_readout[16] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x38, 0x00, 0x08,
                                             0x00, 0x10, 0x18, 0x20, 0x00, 0x00, 0x28, 0x30 };

    if ((dma == 0) || (dma >= 4)) /* 0 is reserved, 4-7: no DMA */
        dma = 0xff;

    lpt_port_remove(dev->lpt);
    lpt_set_fifo_threshold(dev->lpt, (dev->ld_regs[LD_LPT][0xf0] & 0x78) >> 3);
    switch (mode) {
        default:
        case 0x04: /* Printer */
            lpt_set_epp(dev->lpt, 0);
            lpt_set_ecp(dev->lpt, 0);
            lpt_set_ext(dev->lpt, 0);
            break;
        case 0x00: /* SPP */
            lpt_set_epp(dev->lpt, 0);
            lpt_set_ecp(dev->lpt, 0);
            lpt_set_ext(dev->lpt, 1);
            break;
        case 0x01: /* EPP 1.9 and SPP */
        case 0x05: /* EPP 1.7 and SPP */
            mask = 0xfff8;
            lpt_set_epp(dev->lpt, 1);
            lpt_set_ecp(dev->lpt, 0);
            lpt_set_ext(dev->lpt, 0);
            break;
        case 0x02: /* ECP */
            lpt_set_epp(dev->lpt, 0);
            lpt_set_ecp(dev->lpt, 1);
            lpt_set_ext(dev->lpt, 0);
            break;
        case 0x03: /* ECP and EPP 1.9 */
        case 0x07: /* ECP and EPP 1.7 */
            mask = 0xfff8;
            lpt_set_epp(dev->lpt, 1);
            lpt_set_ecp(dev->lpt, 1);
            lpt_set_ext(dev->lpt, 0);
            break;
    }
    if (ld_enabled(dev, LD_LPT)) {
        base = make_port(dev, LD_LPT) & mask;
        if ((base >= 0x0100) && (base <= base_limit(dev, 0x0ffc & mask)))
            lpt_port_setup(dev->lpt, base);
    }
    /* CR70 = 0 selects no interrupt (data sheet Table 66). */
    lpt_port_irq(dev->lpt, irq ? irq : 0xff);
    lpt_port_dma(dev->lpt, dma);
    lpt_set_cnfgb_readout(dev->lpt, irq_readout[irq] | ((dma == 0xff) ? 0x00 : dma));
}

static void
lpc47b27x_serial_handler(lpc47b27x_t *dev, const int uart)
{
    const uint8_t ld = LD_SP1 + uart;

    dev->uart_base[uart] = 0x0000;
    if (ld_enabled(dev, ld)) {
        const uint16_t base = make_port(dev, ld) & 0xfff8;

        if ((base >= 0x0100) && (base <= base_limit(dev, 0x0ff8)))
            dev->uart_base[uart] = base;
    }

    /* The UART core decodes its default COM base at init, so
       always remove before re-adding: an inactive logical device
       must not stay exposed at 03F8h/02F8h. An inactive or
       baseless port also drops its IRQ (data sheet p. 160,
       note A). */
    serial_remove(dev->uart[uart]);
    if (dev->uart_base[uart])
        serial_setup(dev->uart[uart], dev->uart_base[uart], 0xff);

    /* CRF0 bit 1 high speed (230.4/460.8 kbaud) and bit 0 MIDI
       mode (31.25 kbaud): clock source switching. The data
       sheet's special divisor encoding (32770/32769, Table 30)
       is approximated by a 4x clock, so divisor 1/2 select
       460800/230400. */
    if (dev->ld_regs[ld][0xf0] & 0x01)
        serial_set_clock_src(dev->uart[uart], 2000000.0);
    else if (dev->ld_regs[ld][0xf0] & 0x02)
        serial_set_clock_src(dev->uart[uart], 7372800.0);
    else
        serial_set_clock_src(dev->uart[uart], 1843200.0);

    /* CRF0 bit 7 of serial port 1: both UARTs share one IRQ;
       either port may carry the selection (Table 70, note 1).
       Only enabled ports with a base assert it. */
    if (dev->ld_regs[LD_SP1][0xf0] & 0x80) {
        uint8_t irq = dev->ld_regs[LD_SP1][0x70] & 0x0f;

        if (!irq)
            irq = dev->ld_regs[LD_SP2][0x70] & 0x0f;
        for (int i = 0; i < 2; i++)
            serial_irq(dev->uart[i],
                       (irq && dev->uart_base[i]) ? irq : 0xff);
    } else {
        const uint8_t irq = dev->ld_regs[ld][0x70] & 0x0f;

        serial_irq(dev->uart[uart],
                   (irq && dev->uart_base[uart]) ? irq : 0xff);
    }
}

static void
lpc47b27x_kbc_handler(lpc47b27x_t *dev)
{
    const uint8_t  irq_kbd  = dev->ld_regs[LD_KBC][0x70] & 0x0f;
    const uint8_t  irq_aux  = dev->ld_regs[LD_KBC][0x72] & 0x0f;

    if (dev->regs[0x2c] & 0x40) {
        /* CR2C bit 6: 8042 held in reset. */
        dev->kbc_base = 0x0000;
        kbc_at_handler(0, 0x0060, dev->kbc);
        kbc_at_set_irq(0, 0xffff, dev->kbc);
        kbc_at_set_irq(1, 0xffff, dev->kbc);
        return;
    }

    if (dev->kbc_always) {
        /* Board strapping (LPC47B27X_KBC_ALWAYS): the 8042 host
           interface is always decoded at 60h/64h with the keyboard
           on IRQ 1 and the mouse on IRQ 12. The CA810 BIOS never
           activates logical device 7 nor programs CR70/CR72 (it
           only writes CR30 = 00h once, early in POST), yet the
           keyboard works on the real board, so on that board
           neither the Activate bit nor the IRQ select defaults
           of 0 gate the KBC. A programmed CR70/CR72 still
           overrides the IRQ. */
        dev->kbc_base = 0x0060;
        kbc_at_handler(1, dev->kbc_base, dev->kbc);
        kbc_at_set_irq(0, irq_kbd ? irq_kbd : 1, dev->kbc);
        kbc_at_set_irq(1, irq_aux ? irq_aux : 12, dev->kbc);
        return;
    }

    /* Data sheet behaviour: the KBC follows the Activate bit, and
       CR70/CR72 = 0 selects no interrupt. */
    {
        const int active = ld_active(dev, LD_KBC);

        dev->kbc_base = active ? 0x0060 : 0x0000;
        /* Always rewire: the KBC core decodes 60h/64h at init,
           so an inactive device must be explicitly removed. */
        kbc_at_handler(active, 0x0060, dev->kbc);
        kbc_at_set_irq(0, (active && irq_kbd) ? irq_kbd : 0xffff, dev->kbc);
        kbc_at_set_irq(1, (active && irq_aux) ? irq_aux : 0xffff, dev->kbc);
    }
}

static void
lpc47b27x_game_handler(lpc47b27x_t *dev)
{
    uint16_t base = 0x0000;

    if (ld_enabled(dev, LD_GAME)) {
        base = make_port(dev, LD_GAME);
        if ((base < 0x0100) || (base > base_limit(dev, 0x0fff)))
            base = 0x0000;
    }
    gameport_remap(dev->gameport, base);
}

/* PME runtime offsets that are reserved (read 0) or read-only,
   and the write-1-to-clear status offsets (data sheet Tables
   59 and 60). */
static int
pme_reserved(const uint16_t offs)
{
    switch (offs) {
        case 0x01: case 0x03: case 0x09: case 0x0f: case 0x15:
        case 0x1b: case 0x1d: case 0x2e: case 0x49: case 0x4a:
        case 0x51:
            return 1;
        default:
            return 0;
    }
}

static int
pme_read_only(const uint16_t offs)
{
    switch (offs) {
        case 0x1f: case 0x20: case 0x21: /* FIFO/data-rate shadows */
        case 0x59: case 0x5a:             /* fan tachometers */
            return 1;
        default:
            return pme_reserved(offs);
    }
}

static int
pme_write_1_clear(const uint16_t offs)
{
    switch (offs) {
        case 0x00:                        /* PME_STS */
        case 0x04: case 0x05: case 0x06:  /* PME_STS1-5 */
        case 0x07: case 0x08:
        case 0x12: case 0x13: case 0x14:  /* SMI_STS3-5; SMI_STS1/2
                                             are source-cleared */
        case 0x1c:                        /* MSC_STS */
            return 1;
        default:
            return 0;
    }
}

/* Reserved-bit masks for writable PME runtime registers
   (data sheet Table 60); 0xff where every bit is defined. */
static uint8_t
pme_write_mask(const uint16_t offs)
{
    switch (offs) {
        case 0x02: return 0x01; /* PME_EN */
        case 0x16: return 0xb6; /* SMI_EN1 */
        case 0x17: case 0x18: return 0xf7;
        case 0x1a: return 0xcf;
        case 0x1e: return 0x03; /* Force Disk Change */
        case 0x22: return 0xf9; /* Device Disable */
        case 0x2f: return 0x83; /* GP24 */
        case 0x4c: return 0xf7;
        case 0x4e: return 0x0f;
        case 0x50: return 0x03;
        case 0x52: return 0x80; /* WDT_TIME_OUT */
        case 0x54: return 0xf7; /* WDT_CFG */
        case 0x55: return 0x0d; /* WDT_CTRL */
        case 0x5d: case 0x5e: return 0x03; /* LED1/2 */
        default:
            if ((offs >= 0x23) && (offs <= 0x48)) {
                /* GPIO config: bit 0 direction, bit 1 polarity,
                   alternate function, bit 7 output type. */
                switch (offs) {
                    case 0x2c: case 0x2d: case 0x3c: case 0x3e:
                    case 0x3f: case 0x40: case 0x41: case 0x42:
                    case 0x43: case 0x44: case 0x45: case 0x46:
                    case 0x47: case 0x48:
                        return 0x8f;
                    default:
                        return 0x87;
                }
            }
            return 0xff;
    }
}

static void lpc47b27x_ld_handler(lpc47b27x_t *dev, const uint8_t ld);
static void lpc47b27x_wdt_reload(lpc47b27x_t *dev);
static void lpc47b27x_wdt_timeout(void *priv);

/* A wake event: latch the status bit regardless of its enable,
   and PME_STS when the event is enabled (data sheet p. 116).
   The nIO_PME pin routing is board-specific and not driven. */
static void
lpc47b27x_pme_event(lpc47b27x_t *dev, const uint16_t sts_offs,
                    const uint8_t bit)
{
    dev->pme_regs[sts_offs] |= bit;
    if (dev->pme_regs[sts_offs + 6] & bit)
        dev->pme_regs[0x00] |= 0x01;
}

static uint8_t
lpc47b27x_pme_read(uint16_t port, void *priv)
{
    lpc47b27x_t *dev = (lpc47b27x_t *) priv;

    const uint16_t offs = port - dev->pme_base;

    if (offs >= 0x80)
        return 0xff;
    if (offs >= sizeof(dev->pme_regs))
        return 0x00; /* +60-7Fh reserved, read 0 */
    if (pme_reserved(offs))
        return 0x00;

    switch (offs) {
        case 0x10: { /* SMI_STS1: source-cleared, synthesized */
            uint8_t ret = 0x00;

            if (!ld_enabled(dev, LD_LPT) || dev->lpt->irq_state)
                ret |= 0x02; /* PINT */
            if (dev->uart[1]->int_status)
                ret |= 0x04;
            if (dev->uart[0]->int_status)
                ret |= 0x08;
            if (dev->fdc->interrupt)
                ret |= 0x10;
            if (dev->mpu_irq)
                ret |= 0x20;
            if (dev->pme_regs[0x55] & 0x01)
                ret |= 0x80; /* WDT */
            return ret;
        }
        case 0x11: { /* SMI_STS2: source-cleared; IRINT read-clears */
            const uint8_t ret = dev->pme_regs[0x11] & 0x17;

            dev->pme_regs[0x11] &= ~0x04;
            return ret;
        }
        case 0x1f:
            return fdc_get_shadow(dev->fdc);
        case 0x20:
            return serial_get_shadow(dev->uart[0]) & ~0x30;
        case 0x21:
            return serial_get_shadow(dev->uart[1]) & ~0x30;
        case 0x55: /* WDT_CTRL bit 2 is write-only */
            return dev->pme_regs[0x55] & ~0x04;
        default:
            return dev->pme_regs[offs];
    }
}

static void
lpc47b27x_pme_write(uint16_t port, uint8_t val, void *priv)
{
    lpc47b27x_t *dev = (lpc47b27x_t *) priv;

    const uint16_t offs = port - dev->pme_base;

    if ((offs >= sizeof(dev->pme_regs)) || pme_read_only(offs))
        return;
    if ((offs == 0x10) || (offs == 0x11))
        return; /* SMI_STS1/2 are source-cleared, not W1C */
    if (pme_write_1_clear(offs)) {
        dev->pme_regs[offs] &= ~val;
        return;
    }

    val &= pme_write_mask(offs);

    if ((offs >= 0x4b) && (offs <= 0x50)) {
        /* GPIO data: writes to input-configured pins are
           ignored (data sheet Table 57). */
        static const uint8_t cfg_base[6] = { 0x23, 0x2b, 0x33,
                                             0x3b, 0x3f, 0x47 };
        uint8_t              keep        = 0x00;

        for (int i = 0; i < 8; i++) {
            const uint16_t cfg = cfg_base[offs - 0x4b] + i;

            if ((cfg <= 0x48) && !pme_reserved(cfg) &&
                !(dev->pme_regs[cfg] & 0x01))
                keep |= (1 << i);
        }
        dev->pme_regs[offs] = (dev->pme_regs[offs] & ~keep) |
                              (val & keep);
        return;
    }

    if (offs == 0x1e) {
        /* Force Disk Change: bits can be set but not cleared
           by software. */
        dev->pme_regs[0x1e] |= val;
        for (int i = 0; i < 2; i++)
            if (val & (1 << i))
                fdc_set_fdd_changed(dev->fdc, i, 1);
        return;
    }

    dev->pme_regs[offs] = val;

    if (offs == 0x22) {
        /* Device Disable takes effect immediately. */
        lpc47b27x_ld_handler(dev, LD_FDC);
        lpc47b27x_ld_handler(dev, LD_LPT);
        lpc47b27x_ld_handler(dev, LD_SP1);
        lpc47b27x_ld_handler(dev, LD_SP2);
        lpc47b27x_ld_handler(dev, LD_MIDI);
        fdc_set_swwp(dev->fdc, (val & 0x01) ||
                               (dev->ld_regs[LD_FDC][0xf1] & 0x01));
    } else if ((offs == 0x52) || (offs == 0x53)) {
        if (dev->pme_regs[0x53])
            lpc47b27x_wdt_reload(dev);
        else if (timer_is_on(&dev->wdt_timer))
            timer_stop(&dev->wdt_timer);
    } else if (offs == 0x55) {
        if (val & 0x04) /* Force Timeout, self-clearing */
            lpc47b27x_wdt_timeout(dev);
        else {
            const int irq = (dev->pme_regs[0x54] >> 4) & 0x0f;

            if ((irq != 0) && (irq != 2)) {
                if (val & 0x01)
                    picintlevel(1 << irq, &dev->wdt_irq_state);
                else
                    picintclevel(1 << irq, &dev->wdt_irq_state);
            }
        }
        dev->pme_regs[0x55] &= ~0x04;
    }
}

static void
lpc47b27x_pme_handler(lpc47b27x_t *dev)
{
    const uint16_t old_base = dev->pme_base;
    const int      old_on   = dev->pme_mapped;

    dev->pme_base   = make_port(dev, LD_PME) & 0xff80;
    dev->pme_mapped = ld_active(dev, LD_PME) &&
                      (dev->pme_base <= base_limit(dev, 0x0f00));

    if ((dev->pme_base != old_base) || (dev->pme_mapped != old_on)) {
        if (old_on)
            io_removehandler(old_base, 0x0080,
                             lpc47b27x_pme_read, NULL, NULL,
                             lpc47b27x_pme_write, NULL, NULL, dev);
        if (dev->pme_mapped)
            io_sethandler(dev->pme_base, 0x0080,
                          lpc47b27x_pme_read, NULL, NULL,
                          lpc47b27x_pme_write, NULL, NULL, dev);
    }
}

static void
lpc47b27x_midi_handler(lpc47b27x_t *dev)
{
    uint16_t base = 0x0000;

    if (ld_enabled(dev, LD_MIDI)) {
        base = make_port(dev, LD_MIDI) & 0xfffe;
        if ((base < 0x0100) || (base > base_limit(dev, 0x0ffe)))
            base = 0x0000;
    }
    mpu401_change_addr(dev->mpu, base);
    /* An inactive device never asserts its IRQ (data sheet
       pp. 71/73); 0 also selects no interrupt. */
    mpu401_setirq(dev->mpu, base ? (dev->ld_regs[LD_MIDI][0x70] & 0x0f) : 0);
}

/* Watchdog (PME runtime +52-55h, data sheet p. 113): counts
   WDT_VAL minutes or seconds, then sets WDT_CTRL bit 0 and
   reflects it on the mapped IRQ. There is no reset output.
   Reload events (keyboard/mouse IRQ, port 201h access) are
   not hooked into the core; writing WDT_VAL reloads. */
static void
lpc47b27x_wdt_timeout(void *priv)
{
    lpc47b27x_t *dev = (lpc47b27x_t *) priv;
    const int    irq = (dev->pme_regs[0x54] >> 4) & 0x0f;

    dev->pme_regs[0x55] |= 0x01;
    if ((irq != 0) && (irq != 2))
        picintlevel(1 << irq, &dev->wdt_irq_state);
    if (dev->pme_regs[0x16] & 0x80)
        lpc47b27x_pme_event(dev, 0x06, 0x08); /* via DEVINT */
}

static void
lpc47b27x_wdt_reload(lpc47b27x_t *dev)
{
    double period = (double) dev->pme_regs[0x53] * 1000000.0;
    const int irq = (dev->pme_regs[0x54] >> 4) & 0x0f;

    if (!(dev->pme_regs[0x52] & 0x80))
        period *= 60.0;
    dev->pme_regs[0x55] &= ~0x01;
    if ((irq != 0) && (irq != 2))
        picintclevel(1 << irq, &dev->wdt_irq_state);
    if (timer_is_on(&dev->wdt_timer))
        timer_stop(&dev->wdt_timer);
    if (dev->pme_regs[0x53])
        timer_on_auto(&dev->wdt_timer, period);
}

/* Keyboard/mouse wake status (PME_STS1 bits 3-5) and the
   KINT/MINT SMI status bits, from the KBC wire hook. */
static void
lpc47b27x_kbc_wire(void *priv, int channel, uint8_t val)
{
    lpc47b27x_t *dev = (lpc47b27x_t *) priv;

    if (channel == 1) {
        dev->pme_regs[0x11] |= 0x02; /* KINT */
        lpc47b27x_pme_event(dev, 0x04, 0x08);
        if (!(dev->ld_regs[LD_PME][0xf0] & 0x02) &&
            (val == dev->pme_regs[0x5f]))
            lpc47b27x_pme_event(dev, 0x04, 0x20); /* SPEKEY */
    } else if (channel == 2) {
        dev->pme_regs[0x11] |= 0x01; /* MINT */
        lpc47b27x_pme_event(dev, 0x04, 0x10);
    }
}

static void
lpc47b27x_mpu_irq(void *priv, int set)
{
    ((lpc47b27x_t *) priv)->mpu_irq = !!set;
}

static void
lpc47b27x_ld_handler(lpc47b27x_t *dev, const uint8_t ld)
{
    switch (ld) {
        case LD_FDC:
            lpc47b27x_fdc_handler(dev);
            break;
        case LD_LPT:
            lpc47b27x_lpt_handler(dev);
            break;
        case LD_SP1:
            lpc47b27x_serial_handler(dev, 0);
            break;
        case LD_SP2:
            lpc47b27x_serial_handler(dev, 1);
            break;
        case LD_KBC:
            lpc47b27x_kbc_handler(dev);
            break;
        case LD_GAME:
            lpc47b27x_game_handler(dev);
            break;
        case LD_PME:
            lpc47b27x_pme_handler(dev);
            break;
        case LD_MIDI:
            lpc47b27x_midi_handler(dev);
            break;
        default:
            break;
    }
}

static void
lpc47b27x_cfg_handler(lpc47b27x_t *dev)
{
    const uint16_t new_base = (uint16_t) ((dev->regs[0x27] << 8) |
                                          (dev->regs[0x26] & 0xfe));

    if (new_base == dev->cfg_base)
        return;

    if (dev->cfg_base != 0x0000)
        io_removehandler(dev->cfg_base, 0x0002,
                         lpc47b27x_read, NULL, NULL,
                         lpc47b27x_write, NULL, NULL, dev);
    dev->cfg_base = new_base;
    if (dev->cfg_base != 0x0000)
        io_sethandler(dev->cfg_base, 0x0002,
                      lpc47b27x_read, NULL, NULL,
                      lpc47b27x_write, NULL, NULL, dev);
}

/* Set a logical device's Activate bit and its linked CR22 Power
   Control bit together, then rewire the device. */
static void
lpc47b27x_set_active(lpc47b27x_t *dev, const uint8_t ld, const int active)
{
    dev->ld_regs[ld][0x30] = active ? 0x01 : 0x00;
    if (pwr_bit[ld] >= 0) {
        if (active)
            dev->regs[0x22] |= (1 << pwr_bit[ld]);
        else
            dev->regs[0x22] &= ~(1 << pwr_bit[ld]);
    }
    lpc47b27x_ld_handler(dev, ld);
}

static void lpc47b27x_soft_reset(lpc47b27x_t *dev);
static void lpc47b27x_rewire(lpc47b27x_t *dev);

static void
lpc47b27x_write(uint16_t port, uint8_t val, void *priv)
{
    lpc47b27x_t *dev   = (lpc47b27x_t *) priv;
    const int    index = !(port & 1);

    if (index) {
        if (!dev->config_mode) {
            if (val == 0x55) {
                dev->config_mode = 1;
                fdc_3f1_enable(dev->fdc, 0);
                lpc47b27x_log("LPC47B27x: [%04X:%08X] configuration mode entered\n",
                              CS, cpu_state.pc);
            }
        } else if (val == 0xaa) {
            dev->config_mode = 0;
            fdc_3f1_enable(dev->fdc, 1);
            lpc47b27x_log("LPC47B27x: [%04X:%08X] configuration mode left\n",
                          CS, cpu_state.pc);
        } else
            dev->cur_reg = val;
        return;
    }

    if (!dev->config_mode)
        return;

    lpc47b27x_log("LPC47B27x: [%04X:%08X] write %02X:%02X = %02X\n",
                  CS, cpu_state.pc, dev->regs[0x07], dev->cur_reg, val);

    if (dev->cur_reg < 0x30) {
        switch (dev->cur_reg) {
            case 0x02: /* Config Control: bit 0 = soft reset, self-clearing */
                if (val & 0x01)
                    lpc47b27x_soft_reset(dev);
                break;
            case 0x07: /* Logical Device Number */
                dev->regs[0x07] = val;
                break;
            case 0x22: /* Power Control, linked to the Activate bits */
                for (uint8_t ld = 0; ld < LD_NUM; ld++) {
                    if ((pwr_bit[ld] >= 0) &&
                        (!!(val & (1 << pwr_bit[ld])) != ld_active(dev, ld)))
                        lpc47b27x_set_active(dev, ld, !!(val & (1 << pwr_bit[ld])));
                }
                dev->regs[0x22] = val & 0xfd; /* bit 1 is reserved */
                break;
            case 0x23: /* Power Mgmt (stored only) */
                dev->regs[0x23] = val & 0x79;
                break;
            case 0x24: /* OSC; bit 6 qualifies base addresses */
                dev->regs[0x24] = val & 0x4e;
                lpc47b27x_rewire(dev);
                break;
            case 0x26: /* Configuration Port Address, low byte */
                dev->regs[0x26] = val & 0xfe;
                break;
            case 0x27: /* Configuration Port Address, high byte: relocates */
                dev->regs[0x27] = val;
                lpc47b27x_cfg_handler(dev);
                break;
            case 0x2c: /* TEST; bit 6 holds the 8042 in reset */
                dev->regs[0x2c] = val;
                lpc47b27x_kbc_handler(dev);
                break;
            case 0x2a: case 0x2b: case 0x2d: case 0x2e: case 0x2f:
                dev->regs[dev->cur_reg] = val; /* TEST, stored only */
                break;
            default: /* reserved, writes ignored */
                break;
        }
        return;
    }

    const uint8_t ld = dev->regs[0x07];

    if (ld >= LD_NUM)
        return;

    switch (ld) {
        case LD_FDC:
            switch (dev->cur_reg) {
                case 0x30:
                    lpc47b27x_set_active(dev, ld, val & 0x01);
                    break;
                case 0x60: case 0x61: case 0x70: case 0x74:
                    dev->ld_regs[ld][dev->cur_reg] = val;
                    lpc47b27x_fdc_handler(dev);
                    break;
                case 0xf0: {
                    const uint8_t old = dev->ld_regs[ld][0xf0];

                    dev->ld_regs[ld][0xf0] = val & 0xdf;
                    if ((old ^ val) & 0x01)
                        fdc_update_enh_mode(dev->fdc, val & 0x01);
                    if ((old ^ val) & 0x0c) {
                        fdc_clear_flags(dev->fdc, FDC_FLAG_PS2 | FDC_FLAG_PS2_MCA);
                        switch (val & 0x0c) {
                            case 0x04: /* 01 = PS/2 */
                                fdc_set_flags(dev->fdc, FDC_FLAG_PS2);
                                break;
                            case 0x00: /* 00 = Model 30 */
                                fdc_set_flags(dev->fdc, FDC_FLAG_PS2_MCA);
                                break;
                            default:
                                break;
                        }
                    }
                    if ((old ^ val) & 0x10)
                        fdc_set_swap(dev->fdc, (val & 0x10) >> 4);
                    break;
                }
                case 0xf1:
                    dev->ld_regs[ld][0xf1] = val & 0x0d;
                    fdc_update_densel_force(dev->fdc, (val & 0x0c) >> 2);
                    /* Forced write protect, ORed with Device
                       Disable bit 0. */
                    fdc_set_swwp(dev->fdc,
                                 (val & 0x01) ||
                                 (dev->pme_regs[0x22] & 0x01));
                    break;
                case 0xf2:
                    dev->ld_regs[ld][0xf2] = val;
                    fdc_update_rwc(dev->fdc, 0, val & 0x03);
                    fdc_update_rwc(dev->fdc, 1, (val & 0x0c) >> 2);
                    break;
                case 0xf4: case 0xf5:
                    dev->ld_regs[ld][dev->cur_reg] = val & 0x5b;
                    fdc_update_drvrate(dev->fdc, dev->cur_reg - 0xf4,
                                       (val & 0x18) >> 3);
                    break;
                default:
                    break;
            }
            break;
        case LD_LPT:
            switch (dev->cur_reg) {
                case 0x30:
                    lpc47b27x_set_active(dev, ld, val & 0x01);
                    break;
                case 0x60: case 0x61: case 0x70: case 0x74:
                    dev->ld_regs[ld][dev->cur_reg] = val;
                    lpc47b27x_lpt_handler(dev);
                    break;
                case 0xf0:
                    dev->ld_regs[ld][0xf0] = val;
                    lpc47b27x_lpt_handler(dev);
                    break;
                case 0xf1:
                    dev->ld_regs[ld][0xf1] = val & 0x03;
                    break;
                default:
                    break;
            }
            break;
        case LD_SP1:
        case LD_SP2:
            switch (dev->cur_reg) {
                case 0x30:
                    lpc47b27x_set_active(dev, ld, val & 0x01);
                    break;
                case 0x60: case 0x61: case 0x70:
                    dev->ld_regs[ld][dev->cur_reg] = val;
                    lpc47b27x_serial_handler(dev, ld - LD_SP1);
                    break;
                case 0x62: case 0x63: /* CIrCC base, stored only */
                    if (ld == LD_SP2)
                        dev->ld_regs[ld][dev->cur_reg] =
                            val & ((dev->cur_reg == 0x63) ? 0xf8 : 0xff);
                    break;
                case 0x74:
                    if (ld == LD_SP2)
                        dev->ld_regs[ld][0x74] = val & 0x07;
                    break;
                case 0xf0:
                    dev->ld_regs[ld][0xf0] = val & ((ld == LD_SP1) ? 0x83 : 0x03);
                    lpc47b27x_serial_handler(dev, 0);
                    lpc47b27x_serial_handler(dev, 1);
                    break;
                case 0xf1: /* IR config, bit 7 reserved */
                    if (ld == LD_SP2)
                        dev->ld_regs[ld][0xf1] = val & 0x7f;
                    break;
                case 0xf2:
                    if (ld == LD_SP2)
                        dev->ld_regs[ld][0xf2] = val;
                    break;
                default:
                    break;
            }
            break;
        case LD_KBC:
            switch (dev->cur_reg) {
                case 0x30:
                    lpc47b27x_set_active(dev, ld, val & 0x01);
                    break;
                case 0x70: case 0x72:
                    dev->ld_regs[ld][dev->cur_reg] = val & 0x0f;
                    lpc47b27x_kbc_handler(dev);
                    break;
                case 0xf0: /* KRST_GA20, stored only; bits 1:0 reserved */
                    dev->ld_regs[ld][0xf0] = val & 0xfc;
                    break;
                default:
                    break;
            }
            break;
        case LD_GAME:
            switch (dev->cur_reg) {
                case 0x30:
                    lpc47b27x_set_active(dev, ld, val & 0x01);
                    break;
                case 0x60: case 0x61:
                    dev->ld_regs[ld][dev->cur_reg] = val;
                    lpc47b27x_game_handler(dev);
                    break;
                default:
                    break;
            }
            break;
        case LD_PME:
            switch (dev->cur_reg) {
                case 0x30:
                    lpc47b27x_set_active(dev, ld, val & 0x01);
                    break;
                case 0x60: case 0x61:
                    dev->ld_regs[ld][dev->cur_reg] = val;
                    lpc47b27x_pme_handler(dev);
                    break;
                case 0xf0: case 0xf1:
                    dev->ld_regs[ld][dev->cur_reg] = val & 0x03;
                    break;
                default:
                    break;
            }
            break;
        case LD_MIDI:
            switch (dev->cur_reg) {
                case 0x30:
                    lpc47b27x_set_active(dev, ld, val & 0x01);
                    break;
                case 0x60:
                    dev->ld_regs[ld][0x60] = val & 0x0f;
                    lpc47b27x_midi_handler(dev);
                    break;
                case 0x61:
                    dev->ld_regs[ld][0x61] = val & 0xfe;
                    lpc47b27x_midi_handler(dev);
                    break;
                case 0x70:
                    dev->ld_regs[ld][0x70] = val & 0x0f;
                    lpc47b27x_midi_handler(dev);
                    break;
                default:
                    break;
            }
            break;
        default: /* reserved logical devices */
            break;
    }
}

static uint8_t
lpc47b27x_read(uint16_t port, void *priv)
{
    const lpc47b27x_t *dev = (const lpc47b27x_t *) priv;
    uint8_t            ret = 0xff;

    if (!dev->config_mode)
        return ret;

    if (!(port & 1))
        ret = dev->cur_reg;
    else if (dev->cur_reg < 0x30) {
        switch (dev->cur_reg) {
            case 0x20: /* Device ID, hard wired */
                ret = 0x51;
                break;
            case 0x21: /* Device Rev, hard wired; exact value unverified */
                ret = 0x00;
                break;
            case 0x02: case 0x07: case 0x22: case 0x23: case 0x24:
            case 0x26: case 0x27: case 0x2a ... 0x2f:
                ret = dev->regs[dev->cur_reg];
                break;
            default: /* reserved, reads return 0 */
                ret = 0x00;
                break;
        }
    } else if (dev->regs[0x07] < LD_NUM)
        ret = dev->ld_regs[dev->regs[0x07]][dev->cur_reg];
    else /* unimplemented logical device: reads return 0 */
        ret = 0x00;

    lpc47b27x_log("LPC47B27x: [%04X:%08X] read %02X:%02X = %02X\n",
                  CS, cpu_state.pc, dev->regs[0x07], dev->cur_reg, ret);
    return ret;
}

/* Reset values from the data sheet configuration register summary
   (Table 62). A soft reset (CR02 bit 0) restores the Activate, base,
   IRQ and DMA registers but not the SMSC-defined CRF0-and-above
   registers, the global CR23/CR24 or the configuration port address;
   the serial port 2 Activate bit is reset by VTR POR only, which a
   machine reset approximates by clearing it like the others. */
static void
lpc47b27x_reset_regs(lpc47b27x_t *dev, const int soft)
{
    if (!soft) {
        const uint8_t test[6] = { dev->regs[0x2a], dev->regs[0x2b],
                                  dev->regs[0x2c], dev->regs[0x2d],
                                  dev->regs[0x2e], dev->regs[0x2f] };

        memset(dev->regs, 0x00, sizeof(dev->regs));
        memcpy(&dev->regs[0x2a], test, sizeof(test)); /* TEST kept */
        memset(dev->ld_regs, 0x00, sizeof(dev->ld_regs));
        /* PME runtime defaults (data sheet Table 59, VTR POR
           column; the machine reset approximates it). */
        memset(dev->pme_regs, 0x00, sizeof(dev->pme_regs));
        dev->pme_regs[0x10] = 0x02; /* SMI_STS1 */
        dev->pme_regs[0x1e] = 0x03; /* Force Disk Change */
        for (uint16_t offs = 0x23; offs <= 0x48; offs++)
            dev->pme_regs[offs] = 0x01; /* GPIO config: input */
        dev->pme_regs[0x2e] = 0x00;     /* reserved */
        dev->pme_regs[0x37] = 0x05;     /* GP34 */
        dev->pme_regs[0x38] = 0x04;     /* GP35 */
        dev->pme_regs[0x42] = 0x00;     /* GP53 */
        dev->pme_regs[0x58] = 0x50;     /* Fan Control */
        dev->regs[0x24] = 0x04;
        dev->regs[0x26] = dev->cfg_4e ? 0x4e : 0x2e;
        dev->regs[0x27] = 0x00;
    } else
        dev->regs[0x07] = 0x00;

    if (soft)
        dev->regs[0x22] &= 0xa0; /* SP2/PME bits: VTR POR only */
    else
        dev->regs[0x22] = 0x00;

    for (uint8_t ld = 0; ld < LD_NUM; ld++) {
        if (!(soft && (ld == LD_SP2))) /* VTR POR only */
            dev->ld_regs[ld][0x30] = 0x00;
        dev->ld_regs[ld][0x60] = 0x00;
        dev->ld_regs[ld][0x61] = 0x00;
        dev->ld_regs[ld][0x62] = 0x00;
        dev->ld_regs[ld][0x63] = 0x00;
        dev->ld_regs[ld][0x70] = 0x00;
        dev->ld_regs[ld][0x72] = 0x00;
        dev->ld_regs[ld][0x74] = 0x00;
    }

    /* FDC: the one legacy device with a default base, IRQ and DMA. */
    dev->ld_regs[LD_FDC][0x60] = 0x03;
    dev->ld_regs[LD_FDC][0x61] = 0xf0;
    dev->ld_regs[LD_FDC][0x70] = 0x06;
    dev->ld_regs[LD_FDC][0x74] = 0x02;

    dev->ld_regs[LD_LPT][0x74] = 0x04; /* no DMA */
    dev->ld_regs[LD_SP2][0x74] = 0x04; /* no DMA */

    /* MPU-401: default base and IRQ. */
    dev->ld_regs[LD_MIDI][0x60] = 0x03;
    dev->ld_regs[LD_MIDI][0x61] = 0x30;
    dev->ld_regs[LD_MIDI][0x70] = 0x05;

    if (!soft) {
        dev->ld_regs[LD_FDC][0xf0]  = 0x0e;
        dev->ld_regs[LD_FDC][0xf2]  = 0xff;
        dev->ld_regs[LD_LPT][0xf0]  = 0x3c;
        dev->ld_regs[LD_SP2][0xf1]  = 0x02;
        dev->ld_regs[LD_SP2][0xf2]  = 0x03;
        fdc_clear_flags(dev->fdc, FDC_FLAG_PS2 | FDC_FLAG_PS2_MCA);
        fdc_set_swap(dev->fdc, 0);
        fdc_update_rwc(dev->fdc, 0, 0x03);
        fdc_update_rwc(dev->fdc, 1, 0x03);
    }
}

static void
lpc47b27x_rewire(lpc47b27x_t *dev)
{
    for (uint8_t ld = 0; ld < LD_NUM; ld++)
        lpc47b27x_ld_handler(dev, ld);
}

static void
lpc47b27x_soft_reset(lpc47b27x_t *dev)
{
    lpc47b27x_reset_regs(dev, 1);
    lpc47b27x_rewire(dev);
}

static void
lpc47b27x_reset(void *priv)
{
    lpc47b27x_t *dev = (lpc47b27x_t *) priv;

    dev->config_mode = 0;
    dev->cur_reg     = 0x00;
    lpc47b27x_reset_regs(dev, 0);
    lpc47b27x_cfg_handler(dev);
    fdc_reset(dev->fdc);
    fdc_3f1_enable(dev->fdc, 1);
    mpu401_reset(dev->mpu);
    lpc47b27x_rewire(dev);
}

static void
lpc47b27x_close(void *priv)
{
    lpc47b27x_t *dev = (lpc47b27x_t *) priv;

    if (timer_is_on(&dev->wdt_timer))
        timer_stop(&dev->wdt_timer);
    free(dev->mpu);
    free(dev);
}

static void *
lpc47b27x_init(const device_t *info)
{
    lpc47b27x_t *dev = (lpc47b27x_t *) calloc(1, sizeof(lpc47b27x_t));

    dev->kbc_always = !!(info->local & LPC47B27X_KBC_ALWAYS);
    dev->cfg_4e     = !!(info->local & LPC47B27X_CFG_4E);

    dev->fdc      = device_add_params(&fdc_at_smc_device, (void *) FDC_FLAG_PNP);
    dev->uart[0]  = device_add_inst(&ns16550_device, 1);
    dev->uart[1]  = device_add_inst(&ns16550_device, 2);
    dev->lpt      = device_add_inst(&lpt_port_device, 1);
    /* The LPC47B272 carries AMI KBC firmware (the trailing "2"). */
    dev->kbc      = device_add_params(&kbc_at_device, (void *) KBC_VEN_AMI);
    dev->gameport = gameport_add(&gameport_sio_1io_device);
    dev->mpu      = (mpu_t *) calloc(1, sizeof(mpu_t));
    mpu401_init(dev->mpu, 0, 0, M_UART, 1);
    mpu401_set_status_clear(dev->mpu, 0x3f);
    mpu401_irq_attach(dev->mpu, lpc47b27x_mpu_irq, NULL, dev);
    kbc_at_set_wire_hook(dev->kbc, lpc47b27x_kbc_wire, dev);
    timer_add(&dev->wdt_timer, lpc47b27x_wdt_timeout, dev, 0);

    lpc47b27x_reset(dev);

    return dev;
}

const device_t lpc47b27x_device = {
    .name          = "SMSC LPC47B27x Super I/O",
    .internal_name = "lpc47b27x",
    .flags         = 0,
    .local         = 0,
    .init          = lpc47b27x_init,
    .close         = lpc47b27x_close,
    .reset         = lpc47b27x_reset,
    .available     = NULL,
    .speed_changed = NULL,
    .force_redraw  = NULL,
    .config        = NULL
};

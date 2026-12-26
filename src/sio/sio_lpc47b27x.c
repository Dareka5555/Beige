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
 *          02Eh/02Fh (SYSOPT strapped low; CR26/CR27 can relocate it),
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
 *          Not implemented: the PME runtime registers are a plain
 *          register file with data sheet defaults, write-1-to-clear
 *          status and reserved offsets reading 0 (GPIO, fan
 *          PWM/tachometer, watchdog, LED, SMI, Device Disable and
 *          wake logic have no effect), the serial port 2 IR
 *          (CIrCC) block, UART MIDI/high-speed modes, the KBC
 *          KRST_GA20 bits (P12 polarity, K/M isolation and latch,
 *          KRESET/Gate A20 and Port 92 selection) and the PME
 *          CLOCKI32/FDC_PP bits, which are stored only. The VTR
 *          power domain is approximated by the machine reset.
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

    fdc_t    *fdc;
    serial_t *uart[2];
    lpt_t    *lpt;
    void     *kbc;
    void     *gameport;
    mpu_t    *mpu;
    int       kbc_always;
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

static void
lpc47b27x_fdc_handler(lpc47b27x_t *dev)
{
    const uint16_t base = make_port(dev, LD_FDC) & 0xfff8;

    fdc_remove(dev->fdc);
    if (ld_active(dev, LD_FDC) && (base >= 0x0100) && (base <= 0x0ff8))
        fdc_set_base(dev->fdc, base);
    /* CR70 = 0 selects no interrupt, CR74 = 0 is reserved and
       4-7 select no DMA (data sheet Tables 66 and 67). The FDC
       core has no no-DMA value, so an invalid selection keeps
       channel 2 while the power-down gate below stops transfers
       for an inactive device. */
    {
        const uint8_t irq = dev->ld_regs[LD_FDC][0x70] & 0x0f;
        const uint8_t dma = dev->ld_regs[LD_FDC][0x74] & 0x07;

        fdc_set_irq(dev->fdc, (ld_active(dev, LD_FDC) && irq) ? irq : 0xff);
        if ((dma >= 1) && (dma <= 3))
            fdc_set_dma_ch(dev->fdc, dma);
    }
    fdc_set_power_down(dev->fdc, !ld_active(dev, LD_FDC));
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
    if (ld_active(dev, LD_LPT)) {
        base = make_port(dev, LD_LPT) & mask;
        if ((base >= 0x0100) && (base <= (0x0ffc & mask)))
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
    const uint8_t  ld       = LD_SP1 + uart;
    const uint16_t old_base = dev->uart_base[uart];

    dev->uart_base[uart] = 0x0000;
    if (ld_active(dev, ld))
        dev->uart_base[uart] = make_port(dev, ld) & 0xfff8;

    /* The UART core decodes its default COM base at init, so
       always remove before re-adding: an inactive logical device
       must not stay exposed at 03F8h/02F8h. */
    serial_remove(dev->uart[uart]);
    if ((dev->uart_base[uart] >= 0x0100) && (dev->uart_base[uart] <= 0x0ff8))
        serial_setup(dev->uart[uart], dev->uart_base[uart],
                     (dev->ld_regs[ld][0x70] & 0x0f) ? (dev->ld_regs[ld][0x70] & 0x0f) : 0xff);
    (void) old_base;

    /* CRF0 bit 7 of serial port 1: both UARTs share one IRQ. The
       high-speed and MIDI mode bits are not implemented. */
    if (dev->ld_regs[LD_SP1][0xf0] & 0x80) {
        /* Shared IRQ: either port may carry the selection (data
           sheet Table 70, note 1). */
        uint8_t irq = dev->ld_regs[LD_SP1][0x70] & 0x0f;

        if (!irq)
            irq = dev->ld_regs[LD_SP2][0x70] & 0x0f;
        serial_irq(dev->uart[0], irq ? irq : 0xff);
        serial_irq(dev->uart[1], irq ? irq : 0xff);
    } else
    {
        const uint8_t irq = dev->ld_regs[ld][0x70] & 0x0f;

        serial_irq(dev->uart[uart], irq ? irq : 0xff);
    }
}

static void
lpc47b27x_kbc_handler(lpc47b27x_t *dev)
{
    const uint16_t old_base = dev->kbc_base;
    const uint8_t  irq_kbd  = dev->ld_regs[LD_KBC][0x70] & 0x0f;
    const uint8_t  irq_aux  = dev->ld_regs[LD_KBC][0x72] & 0x0f;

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
        if (dev->kbc_base != old_base)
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
        if (dev->kbc_base != old_base)
            kbc_at_handler(active, dev->kbc_base, dev->kbc);
        kbc_at_set_irq(0, (active && irq_kbd) ? irq_kbd : 0xffff, dev->kbc);
        kbc_at_set_irq(1, (active && irq_aux) ? irq_aux : 0xffff, dev->kbc);
    }
}

static void
lpc47b27x_game_handler(lpc47b27x_t *dev)
{
    uint16_t base = 0x0000;

    if (ld_active(dev, LD_GAME)) {
        base = make_port(dev, LD_GAME);
        if ((base < 0x0100) || (base > 0x0fff))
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
        case 0x10: case 0x11: case 0x12:  /* SMI_STS1-5 */
        case 0x13: case 0x14:
        case 0x1c:                        /* MSC_STS */
            return 1;
        default:
            return 0;
    }
}

static uint8_t
lpc47b27x_pme_read(uint16_t port, void *priv)
{
    const lpc47b27x_t *dev = (const lpc47b27x_t *) priv;

    const uint16_t offs = port - dev->pme_base;

    if (offs >= sizeof(dev->pme_regs))
        return 0xff;
    return pme_reserved(offs) ? 0x00 : dev->pme_regs[offs];
}

static void
lpc47b27x_pme_write(uint16_t port, uint8_t val, void *priv)
{
    lpc47b27x_t *dev = (lpc47b27x_t *) priv;

    /* Register file only: GPIO, fan, watchdog, LED and wake logic
       behind these registers is not implemented. */
    const uint16_t offs = port - dev->pme_base;

    if ((offs >= sizeof(dev->pme_regs)) || pme_read_only(offs))
        return;
    if (pme_write_1_clear(offs))
        dev->pme_regs[offs] &= ~val;
    else
        dev->pme_regs[offs] = val;
}

static void
lpc47b27x_pme_handler(lpc47b27x_t *dev)
{
    const uint16_t old_base = dev->pme_base;

    dev->pme_base = 0x0000;
    if (ld_active(dev, LD_PME)) {
        const uint16_t base = make_port(dev, LD_PME) & 0xff80;

        if (base <= 0x0f80)
            dev->pme_base = base;
    }

    if (dev->pme_base != old_base) {
        if (old_base != 0x0000)
            io_removehandler(old_base, 0x0060,
                             lpc47b27x_pme_read, NULL, NULL,
                             lpc47b27x_pme_write, NULL, NULL, dev);
        if (dev->pme_base != 0x0000)
            io_sethandler(dev->pme_base, 0x0060,
                          lpc47b27x_pme_read, NULL, NULL,
                          lpc47b27x_pme_write, NULL, NULL, dev);
    }
}

static void
lpc47b27x_midi_handler(lpc47b27x_t *dev)
{
    uint16_t base = 0x0000;

    if (ld_active(dev, LD_MIDI)) {
        base = make_port(dev, LD_MIDI) & 0xfffe;
        if ((base < 0x0100) || (base > 0x0ffe))
            base = 0x0000;
    }
    mpu401_change_addr(dev->mpu, base);
    /* An inactive device never asserts its IRQ (data sheet
       pp. 71/73); 0 also selects no interrupt. */
    mpu401_setirq(dev->mpu, base ? (dev->ld_regs[LD_MIDI][0x70] & 0x0f) : 0);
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

static void
lpc47b27x_soft_reset(lpc47b27x_t *dev);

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
            case 0x24: /* OSC (stored only) */
                dev->regs[0x24] = val & 0x4e;
                break;
            case 0x26: /* Configuration Port Address, low byte */
                dev->regs[0x26] = val & 0xfe;
                break;
            case 0x27: /* Configuration Port Address, high byte: relocates */
                dev->regs[0x27] = val;
                lpc47b27x_cfg_handler(dev);
                break;
            case 0x2a ... 0x2f: /* TEST registers (stored only) */
                dev->regs[dev->cur_reg] = val;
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
                            case 0x00:
                                fdc_set_flags(dev->fdc, FDC_FLAG_PS2);
                                break;
                            case 0x04:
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
                    break;
                case 0xf2:
                    dev->ld_regs[ld][0xf2] = val;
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
                case 0x62: case 0x63: /* CIrCC base, not implemented */
                case 0x74:
                    if (ld == LD_SP2)
                        dev->ld_regs[ld][dev->cur_reg] = val;
                    break;
                case 0xf0:
                    dev->ld_regs[ld][0xf0] = val & ((ld == LD_SP1) ? 0x83 : 0x03);
                    lpc47b27x_serial_handler(dev, 0);
                    lpc47b27x_serial_handler(dev, 1);
                    break;
                case 0xf1:
                case 0xf2:
                    if (ld == LD_SP2)
                        dev->ld_regs[ld][dev->cur_reg] = val;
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
        memset(dev->regs, 0x00, sizeof(dev->regs));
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
        dev->regs[0x26] = 0x2e; /* SYSOPT strapped low */
        dev->regs[0x27] = 0x00;
    } else
        dev->regs[0x07] = 0x00;

    dev->regs[0x22] = 0x00;

    for (uint8_t ld = 0; ld < LD_NUM; ld++) {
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

    free(dev->mpu);
    free(dev);
}

static void *
lpc47b27x_init(const device_t *info)
{
    lpc47b27x_t *dev = (lpc47b27x_t *) calloc(1, sizeof(lpc47b27x_t));

    dev->kbc_always = !!(info->local & LPC47B27X_KBC_ALWAYS);

    dev->fdc      = device_add_params(&fdc_at_smc_device, (void *) FDC_FLAG_PNP);
    dev->uart[0]  = device_add_inst(&ns16550_device, 1);
    dev->uart[1]  = device_add_inst(&ns16550_device, 2);
    dev->lpt      = device_add_inst(&lpt_port_device, 1);
    /* The LPC47B272 carries AMI KBC firmware (the trailing "2"). */
    dev->kbc      = device_add_params(&kbc_at_device, (void *) KBC_VEN_AMI);
    dev->gameport = gameport_add(&gameport_sio_1io_device);
    dev->mpu      = (mpu_t *) calloc(1, sizeof(mpu_t));
    mpu401_init(dev->mpu, 0, 0, M_UART, 1);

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

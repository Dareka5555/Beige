/* NEC PC-98 DIP switches, software switches and display frequency. */

#include <string.h>

#include "pc98_board.h"
#include <beige/io.h>
#include <beige/machine.h>
#include <beige/nvr.h>
#include <beige/sound.h>
#include <beige/plat_unused.h>

#define PC98_VX_DSW3_DEFAULT 0x7eu

/* DA software-DIP NVR image: five decoded bytes. */
#define PC98_DA_SDIP_SIZE 5u

/* The DA and the DX keep three switch bytes, without banks. */
static int
pc98_sdip_is_da(pc98_model_t model)
{
    return (pc98_board(model) == PC98_MODEL_DA) && !pc98_has(model, PC98_FEAT_SDIP24);
}

static char *
pc98_sdip_filename(pc98_model_t model)
{
    static char name[32];

    if (pc98_model_name(model)) {
        snprintf(name, sizeof(name), "%s.%s", pc98_model_name(model),
                 pc98_has(model, PC98_FEAT_CFG_468) ? "cfg" : "sdip");
        return name;
    }
    switch (model) {
        case PC98_MODEL_DA:   return "pc9801da.sdip";
        case PC98_MODEL_AP2:  return "pc9821ap2.sdip";
        case PC98_MODEL_AN:   return "pc9821an.sdip";
        case PC98_MODEL_BX4:  return "pc9801bx4.sdip";
        case PC98_MODEL_XE10: return "pc9821xe10.sdip";
        default:              return "pc9801vx.sdip";
    }
}

/* Pass the switches on to the devices that report them.  The software DIP is
 * loaded before they exist, so pc98_mb_init() calls this again at its end. */
void
pc98_switches_changed(pc98_mb_t *d)
{
    if (d->fdc)
        pc98_fdc_set_switches(d->fdc, d->dsw3);
    if (d->lpt)
        pc98_lpt_set_switches(d->lpt, d->dsw1);
    if (d->mouse)
        pc98_mouse_set_switches(d->mouse, d->dsw1, d->dsw3);
}

/* DA software DIP and strap bytes.
 *
 * 841Eh bit 0, 851Eh bit 4 and 861Eh bit 7 are odd-parity bits.  The
 * DA boot ROM (F800:0135) checks all three bytes; if one has even parity
 * it writes 841Eh=7Fh, 851Eh=E3h and 861Eh=7Fh, resetting the whole set.
 * It does not take every bit from the byte's own port:
 *   - 841Eh's byte has its bit 1 taken from 851Eh bit 1, because 841Eh
 *     bit 1 always reads 1.  So 851Eh bit 1 reads back what was written to
 *     841Eh bit 1, the sound BIOS switch.  The ROM also tests it there to
 *     enable the sound BIOS (F800:18AA) and to set the built-in sound bit
 *     of the memory switches (F800:0E4D);
 *   - 851Eh's byte is port 31h (SW2) but for bit 4, the parity bit, which
 *     comes from 851Eh.  31h bit 4 is the front panel's MEM SW.  So SW2-2,
 *     written to 851Eh bit 1, is read at 31h only.
 * Setup writes the parity bit itself, so keep the bytes exactly as the guest
 * wrote them and do not synthesize parity on read: a raw write with bad
 * parity must survive until the next boot, just as on the real machine.
 *
 * 861Eh bit 5 selects the internal RAM size: 1 = 640KB base, 0 = 512KB
 * base (real-machine POST, 2026-12-09).  The boot ROM reads 7FDBh bit 6
 * before choosing its memory table; the emulated DA mirrors the switch by
 * leaving 80000h-9FFFFh unmapped when bit 5 is clear.
 *
 * 881Eh is a read-only strap on the DA: the real machine returns FFh
 * and ignores writes, so the 26K IRQ stays fixed at INT5/IRQ12.  The
 * YM2203 status bit 7 seen in SNDIRQ is its BUSY flag, not an IRQ flag.
 * 8B1Eh is likewise not touched by the IPL or the 26K sound ROM; do not
 * attach behavior that firmware cannot see.
 */
static void
pc98_sdip_translate(pc98_mb_t *d)
{
    if (pc98_sdip_is_da(d->model)) {
        /* The DA decodes 841Eh/851Eh/861Eh as its three software-DIP
         * bytes and stores 881Eh/8B1Eh as two more.  It has no bank latch.
         * dsw1 bit 0 is the physical display-type switch and reads as the
         * DA high-resolution default; 841Eh bit 0 is parity, not SW1-1.
         * 841Eh bits 5:4 encode asynchronous RS-232C as 11, whereas
         * 7FDDh reads both switches off (00) in that mode.
         * 861Eh bit 0 has the opposite polarity to Beige's dsw3 SW3-1
         * (fixed/auto) bit, while bit 1 matches SW3-2 (1 = 1MB, 0 = 640KB),
         * as on the other SDIP models.  861Eh bit 5 drives RAMKL at 7FDBh bit 6
         * (1 = 640 KB, 0 = 512 KB). Bit 7 is parity, not SW3-8. */
        d->dsw1 = (uint8_t) ((d->sdip[0] ^ (PC98_SW1_5 | PC98_SW1_6)) | PC98_SW1_1);
        /* Front-panel MEM SW is independent of software DIP 2.  With
         * initialization selected, the DA ITF reads 31h bit 4 and rebuilds
         * A3FE2h-A3FFEh, including the 512/640 KB capacity at A3FEAh. */
        d->dsw2 = (uint8_t) ((d->sdip[1] & 0xefu) |
                            (machine_get_config_int("initialize_memory_switch") ? 0x10u : 0));
        d->dsw3 = (uint8_t) ((d->sdip[2] ^ 0x01u) & 0x3fu);
        nec_pc98_set_da_ram_hole(d->chipset, !(d->sdip[2] & 0x20u));
    } else {
        d->dsw1 = d->sdip[0] | 1u;
        d->dsw2 = (uint8_t) (d->sdip[1] & 0xefu);
        /* 871Eh bit 5 is the AP2 board's sound-presence strap.  Do not
         * derive PPI 31h bit 4 from it: the AP2 firmware treats that
         * input as "onboard sound present" and re-enables the sound
         * function in A3FEAh on every cold boot, so Setup's
         * "use no sound" choice cannot survive a reboot.  Keep 871Eh
         * itself untouched; only the derived strap is held low. */
        if (!pc98_has(d->model, PC98_FEAT_ONBOARD_86))
            d->dsw2 |= (uint8_t) ((d->sdip[3] & 0x20u) >> 1);
        d->dsw3 = ((d->sdip[2] & 3u) ^ 1u) | (d->sdip[2] & 0x7cu);
        nec_pc98_set_da_ram_hole(d->chipset, !(d->sdip[2] & 0x20u));
        if (d->model == PC98_MODEL_CE)
            nec_pc98_set_board_sound(d->chipset, 1, !!(d->sdip[0] & 0x02u));
    }
    pc98_switches_changed(d);
    if (d->video) {
        /* SW2-8 ON (0) = GDC 5 MHz, on every model.  The DA's setup menu
         * writes 851Eh=73h for 5 MHz and E3h for 2.5 MHz. */
        d->video->graph_clock_fast = !(d->dsw2 & 0x80u);
        /* Front-bank SDIP 8E1Eh bit 2 maps the CG backup RAM over 56xx/57xx. */
        if (pc98_has(d->model, PC98_FEAT_SDIP_CG) &&
            pc9801_video_set_cg_backup(d->video_dev, (d->sdip[10] & 0x04u) != 0))
            nec_pc98_update_sound_switch(d->chipset);
    }
}

static int
pc98_sdip_load(pc98_mb_t *d)
{
    uint8_t image[sizeof(d->sdip)];
    const size_t size = pc98_sdip_is_da(d->model) ? PC98_DA_SDIP_SIZE
                                                    : sizeof(d->sdip);
    char *path = pc98_sdip_filename(d->model);

    memset(d->sdip, 0xff, sizeof(d->sdip));
    FILE *f = nvr_fopen(path, "rb");
    if (!f)
        return 0;

    const size_t got = fread(image, 1, size, f);
    const int valid = (got == size) && (fgetc(f) == EOF);
    fclose(f);
    if (!valid) {
        pclog("[PC98] %s: invalid software-DIP image, using defaults\n", path);
        (void) remove(nvr_path(path));
        return 0;
    }
    memcpy(d->sdip, image, size);
    pc98_sdip_translate(d);
    return 1;
}

void
pc98_sdip_save(const pc98_mb_t *d)
{
    FILE *f = nvr_fopen(pc98_sdip_filename(d->model), "wb");
    if (!f)
        return;
    if (pc98_has(d->model, PC98_FEAT_CFG_468)) {
        (void) fwrite(d->cfg468, 1, sizeof(d->cfg468), f);
        fclose(f);
        return;
    }
    /* A DA image is the five raw bytes, not the BX4 24-byte bank image. */
    const size_t size = pc98_sdip_is_da(d->model) ? PC98_DA_SDIP_SIZE
                                                   : sizeof(d->sdip);
    (void) fwrite(d->sdip, 1, size, f);
    fclose(f);
}

static int
pc98_sdip_da_offset(uint16_t port)
{
    switch (port) {
        case 0x841e: return 0; /* software DIP 1 */
        case 0x851e: return 1; /* software DIP 2 */
        case 0x861e: return 2; /* software DIP 3 */
        case 0x881e: return 3; /* stored, no parity bit */
        case 0x8b1e: return 4; /* stored, no parity bit */
        default:     return -1;
    }
}

static uint8_t
pc98_sdip_in(uint16_t port, void *priv)
{
    pc98_mb_t *d = priv;
    if (pc98_sdip_is_da(d->model)) {
        const int offset = pc98_sdip_da_offset(port);

        if (offset < 0)
            return 0xffu;
        switch (offset) {
            case 0:
                /* 841Eh bit 1 is the sound BIOS switch (1 = used), but the DA
                 * does not read it back here: real-machine DADIP sees
                 * bit 1 set whether Setup has the ROM enabled or cut off
                 * (2026-12-09).  Keep the stored bit for the 26K mapping
                 * and force the readback high.  Keep the stored parity
                 * bit: the DA does not synthesize it on read, and the boot
                 * ROM resets all three SDIP bytes when 861Eh carries bad
                 * parity.  Masking bit 0 here made a valid 841Eh=7Fh read
                 * back as 7Eh (even parity) and triggered that reset. */
                return (uint8_t) (d->sdip[offset] | 0x02u);
            case 1:
                /* Bit 1 is 841Eh's, the sound BIOS switch. */
                return (uint8_t) ((d->sdip[1] & ~0x02u) | (d->sdip[0] & 0x02u));
            case 2:
                return d->sdip[offset];
            case 3:
                /* 881Eh is a read-only strap on the DA: the real machine
                 * always returns FFh and DA881E writes have no effect. */
                return 0xffu;
            case 4:
                /* DA512 1.1 reads FFh on the original DA in both 512 KB and
                 * 640 KB configurations.  Ignore older saved strap bytes. */
                return 0xffu;
            default:
                return d->sdip[offset];
        }
    }
    return d->sdip[d->sdip_bank * 12u + ((port >> 8) - 0x84u)];
}

static void
pc98_sdip_out(uint16_t port, uint8_t val, void *priv)
{
    pc98_mb_t *d = priv;
    if (pc98_sdip_is_da(d->model)) {
        const int offset = pc98_sdip_da_offset(port);
        if (offset < 0)
            return;
        /* 881Eh and 8B1Eh are read-only straps on the DA.  881Eh
         * always reads FFh (DA881E has no effect); 8B1Eh is likewise
         * not writable.  Do not let the guest change the stored byte. */
        if (offset == 3 || offset == 4)
            return;
        /* Store the byte exactly as written, including its odd-parity bit.
         * The real DA does not synthesize parity on read: a guest that
         * writes bad parity persists it, and the boot ROM resets all three
         * SDIP bytes when 861Eh fails its check.  BIOS Setup supplies the
         * correct parity itself. */
        if (d->sdip[offset] == val)
            return;
        d->sdip[offset] = val;
        if (offset == 0)
            pc98_26k_set_internal_bios(!!(val & 0x02u));
        pc98_sdip_translate(d);
        pc98_sdip_save(d);
        return;
    }
    if (port == 0x8f1f) {
        if (!pc98_has(d->model, PC98_FEAT_SDIP_F6) && (val == 0x80u || val == 0xc0u))
            d->sdip_bank = (val >> 6) & 1u;
    } else {
        const unsigned offset = d->sdip_bank * 12u + ((port >> 8) - 0x84u);
        if (d->sdip[offset] == val)
            return;
        d->sdip[offset] = val;
        /* On the FS and US 841Eh bit 1 set enables the sound BIOS, as on the DA. */
        if ((offset == 0) && (pc98_board(d->model) == PC98_MODEL_DA))
            pc98_26k_set_internal_bios(!!(val & 0x02u));
        /* On the US 881Eh bit 5 set turns the sound itself off. */
        if ((offset == 4) && (d->model == PC98_MODEL_US))
            pc98_26k_set_internal_enabled(!(val & 0x20u));
        pc98_sdip_translate(d);
        /* Persist guest writes, including setup followed by an immediate
         * reset. No firmware bytes or synthesized parity are supplied. */
        pc98_sdip_save(d);
    }
}

/* 00F6h A0h/E0h: the front or back bank of 841Eh-8F1Eh, on the boards that
 * have no 8F1Fh for it. */
void
pc98_sdip_select_bank(pc98_mb_t *d, uint8_t val)
{
    if (pc98_has(d->model, PC98_FEAT_SDIP_F6) && ((val == 0xa0u) || (val == 0xe0u)))
        d->sdip_bank = (val >> 6) & 1u;
}

/* PC-9821As: its settings are in battery RAM of 32 pages.  Writing 046Ch picks
 * a page and goes back to its first byte; each access to 0468h then moves on
 * by one.  The ITF (bank 4) checks the first byte of pages 02h-1Eh (015Bh) and
 * 256 bytes of page 1Fh (01E2h).  Its switches are in page 02h from byte 2:
 * seven values, AAh, 55h and a byte that makes the sum zero (0339h-036Ah),
 * with the defaults at 03F0h.  The board has no wires from them to the ports
 * that show DIP switches: the ITF writes the value for port 31h there itself. */
static uint8_t
pc98_cfg468_in(UNUSED(uint16_t port), void *priv)
{
    pc98_mb_t    *d   = priv;
    const uint8_t val = d->cfg468[d->cfg468_page][d->cfg468_pos];

    (void) port;
    d->cfg468_pos = (d->cfg468_pos + 1u) & 0x1ffu;
    return val;
}

static void
pc98_cfg468_out(uint16_t port, uint8_t val, void *priv)
{
    pc98_mb_t *d = priv;

    if (port == 0x046c) {
        d->cfg468_page = val & 0x1fu;
        d->cfg468_pos  = 0;
        return;
    }
    d->cfg468[d->cfg468_page][d->cfg468_pos] = val;
    d->cfg468_pos                            = (d->cfg468_pos + 1u) & 0x1ffu;
}

static uint8_t
pc98_display_frequency_in(uint16_t port, void *priv)
{
    (void) port;
    return ((pc98_mb_t *) priv)->display_frequency;
}

static void
pc98_display_frequency_out(uint16_t port, uint8_t val, void *priv)
{
    pc98_mb_t *d = (pc98_mb_t *) priv;
    (void) port;
    /* Later PC-98 monitor-frequency selector. Bits 0..1 are writable;
     * bit 7 stays low. */
    d->display_frequency = val & 3u;
    pc9801_video_set_display_freq(d->video_dev, d->display_frequency);
}

uint8_t
pc98_mb_sdip(const void *priv, unsigned index)
{
    const pc98_mb_t *d = (const pc98_mb_t *) priv;

    if ((d == NULL) || (index >= sizeof(d->sdip)))
        return 0xffu;
    return d->sdip[index];
}

void
pc98_sdip_install_io(pc98_mb_t *d)
{
    if (pc98_has(d->model, PC98_FEAT_CFG_468)) {
        io_sethandler(0x0468, 1, pc98_cfg468_in, NULL, NULL, pc98_cfg468_out, NULL, NULL, d);
        io_sethandler(0x046c, 1, NULL, NULL, NULL, pc98_cfg468_out, NULL, NULL, d);
    } else if (pc98_sdip_is_da(d->model)) {
        /* Three software-DIP bytes plus the stored 881Eh/8B1Eh; the DA
         * has no bank latch (bauxite wiki, Undoc2 io_sdip.txt). */
        io_sethandler(0x841e, 1, pc98_sdip_in, NULL, NULL, pc98_sdip_out, NULL, NULL, d);
        io_sethandler(0x851e, 1, pc98_sdip_in, NULL, NULL, pc98_sdip_out, NULL, NULL, d);
        io_sethandler(0x861e, 1, pc98_sdip_in, NULL, NULL, pc98_sdip_out, NULL, NULL, d);
        io_sethandler(0x881e, 1, pc98_sdip_in, NULL, NULL, pc98_sdip_out, NULL, NULL, d);
        io_sethandler(0x8b1e, 1, pc98_sdip_in, NULL, NULL, pc98_sdip_out, NULL, NULL, d);
    } else if (pc98_has(d->model, PC98_FEAT_SDIP24)) {
        for (uint16_t p = 0x841e; p <= 0x8f1e; p += 0x100)
            io_sethandler(p, 1, pc98_sdip_in, NULL, NULL, pc98_sdip_out, NULL, NULL, d);

        io_sethandler(0x8f1f, 1, NULL, NULL, NULL, pc98_sdip_out, NULL, NULL, d);
    }
    if (pc98_has(d->model, PC98_FEAT_EXT_IO)) {
        io_sethandler(0x09a8, 1, pc98_display_frequency_in, NULL, NULL,
                      pc98_display_frequency_out, NULL, NULL, d);
    }
}

void
pc98_switches_init(pc98_mb_t *d)
{
    /* VX factory DIP defaults.  In particular SW2 bit 1 must be 1: a zero
     * selects Terminal Mode and the firmware intentionally avoids the normal
     * local display path.  SW1 bit 0 selects the normal PC-98 24 kHz display.
     * SW1-3 reads high for a CRT, rather than a plasma display. */
    d->dsw1 = PC98_SW1_1 | PC98_SW1_3;
    /* SW1-1 stays set whatever the H98S display setting is.  The ITF reads it
     * back as port 33h bit 3 and branches on it at F800:81D0: clear writes the
     * configuration block to the EEPROM and powers off with SYSTEM SHUTDOWN,
     * set runs the EEPROM setup at F800:8277, which then reads the bit clear
     * again through port 467h before its protected-mode test.  The display
     * type itself reaches the firmware through port 431h bit 2. */
    d->dsw2 = 0xe3;
    if (((pc98_board(d->model) == PC98_MODEL_VX) || (d->model == PC98_MODEL_H98S)) && machine_get_config_int("gdc_clock_fast"))
        d->dsw2 &= ~0x80u;
    if (d->video) {
        d->video->graph_clock_fast   = !(d->dsw2 & 0x80u);
        d->video->ex_video_ff[0x41]  = d->video->ex_video_ff[0x42] = d->video->graph_clock_fast ? 1u : 0u;
    }
    /* The VX ships with SW3-1 and SW3-2 OFF. BEh D2 reads 0 for automatic
     * switching and D3 reads 1 for the 1MB startup preference. */
    d->dsw3 = PC98_VX_DSW3_DEFAULT;
    if ((pc98_board(d->model) == PC98_MODEL_VX) || (d->model == PC98_MODEL_H98S)) {
        if (machine_get_config_int("floppy_fixed_ports"))
            d->dsw3 |= 1u;
    } else if (pc98_has(d->model, PC98_FEAT_CFG_468)) {
        FILE *f = nvr_fopen(pc98_sdip_filename(d->model), "rb");
        if (!f || (fread(d->cfg468, 1, sizeof(d->cfg468), f) != sizeof(d->cfg468))) {
            /* The ITF's own defaults, so that a new machine starts without
             * asking for its switches to be set. */
            static const uint8_t defaults[10] = { 0xc1, 0x8c, 0x80, 0x84, 0x00, 0x00, 0x00, 0xaa, 0x55, 0xb0 };
            memset(d->cfg468, 0x00, sizeof(d->cfg468));
            memcpy(&d->cfg468[2][1], defaults, sizeof(defaults));
            /* Bit 2: normal mode.  Clear, the ITF goes on to the high-resolution
             * one, a mode Beige doesn't have here. */
            d->cfg468[0x1f][0] = 0x04;
        }
        if (f)
            fclose(f);
    } else if (pc98_has(d->model, PC98_FEAT_SDIP24)) {
        if (!pc98_sdip_load(d)) {
            /* The values the FS, US and Ce write themselves when the switches
             * fail their parity check, which ends in a request to set them:
             * start with them, as a machine from the shop. */
            static const uint8_t defaults[24] = {
                0x7f, 0xe3, 0x7f, 0x3e, 0xdc, 0x70, 0x39, 0x7c, 0x7f, 0x0b, 0xd0, 0xfe,
                0x7f, 0x7f, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0xfe, 0x00
            };
            if (pc98_has(d->model, PC98_FEAT_SDIP_F6)) {
                static const uint8_t fs_defaults[12] = {
                    0x7f, 0xe3, 0x7f, 0x3e, 0xdc, 0x7f, 0xff, 0x7f, 0x7f, 0x7f, 0xfb, 0x7f
                };
                memcpy(d->sdip, defaults, sizeof(defaults));
                if (d->model == PC98_MODEL_FS) {
                    memcpy(d->sdip, fs_defaults, sizeof(fs_defaults));
                    memset(&d->sdip[12], 0x80, 12);
                } else if (d->model == PC98_MODEL_CE)
                    d->sdip[1] = 0x63u;
            }
            pc98_sdip_translate(d);
        }
    } else if (pc98_sdip_is_da(d->model)) {
        /* The DA setup menu stores five software-DIP bytes (841Eh/851Eh/861Eh
         * plus the extended 881Eh/8B1Eh storage) in battery-backed memory.
         * With no saved image, use the factory settings the boot ROM writes
         * when it finds the bytes invalid. */
        /* MEM SW selects the firmware initialization input at 31h bit 4.
         * Keep the separately stored software-DIP settings across boots. */
        if (!pc98_sdip_load(d)) {
            memset(d->sdip, 0xff, sizeof(d->sdip));
            d->sdip[0] = 0x7fu;
            d->sdip[1] = 0xe3u;
            d->sdip[2] = 0x7fu;
            d->sdip[3] = 0xffu;
            d->sdip[4] = 0xffu; /* read-only 8B1Eh strap; see pc98_sdip_in */
            pc98_sdip_translate(d);
        }
    }
    if (d->h98s)
        pc98_h98s_map_ram(d);
    /* The H98S ships with 2HD drives and wires SW3-1/SW3-2 to the fixed 1MB
     * FDC interface.  Its ITF talks to 90h/92h/94h directly from the first
     * boot attempt, so the 640KB identity must not be the power-on default. */
    if (d->h98s)
        d->dsw3 |= 3u;
}

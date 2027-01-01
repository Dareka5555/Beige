/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the Beige distribution.
 *
 *          Implementation of Socket 478 machines.
 *
 * Authors: Beige contributors.
 *
 *          Copyright 2026-2027 Beige contributors.
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <beige/beige.h>
#include <beige/mem.h>
#include <beige/io.h>
#include <beige/rom.h>
#include <beige/pci.h>
#include <beige/device.h>
#include <beige/chipset.h>
#include <beige/ioapic_routes.h>
#include <beige/hdc.h>
#include <beige/hdc_ide.h>
#include <beige/keyboard.h>
#include <beige/flash.h>
#include <beige/sio.h>
#include <beige/hwm.h>
#include <beige/spd.h>
#include <beige/video.h>
#include "cpu.h"
#include <beige/machine.h>
#include <beige/clock.h>
#include <beige/postled.h>
#include <beige/sound.h>
#include <beige/snd_ac97.h>
#include <beige/thread.h>
#include <beige/timer.h>
#include <beige/network.h>
#include <beige/plat_unused.h>

/* Beige: the ASUS P4B, Intel 845 (SDR) + ICH2, Socket 478. Its $PIR wires
   the slots as the CUSL2-C's (devices 09h-0Dh on PIRQE-H, 0Eh on PIRQC/D/
   A/B); device 08h on bus 2 (PIRQE, the CNR's LAN) is not fitted. Winbond
   W83627HF Super I/O and the ASUS AS99127F hardware monitor, as the
   CUSL2-C's; the ALC201A codec is stood in for by the ALC100 (the same
   family; Realtek's drivers take both). The JEN jumper chooses the bus and
   ratio from the DIP switches (the FWH's GPI[3:0]) or, JumperFree, from
   Setup through the ICS950227 clock: AS99127F 84h bit 0, set in jumper
   mode. JumperFree opens Setup once for a processor just fitted (AS99127F
   82h bit 0 clear) and resets through CLKRST to apply what was chosen,
   which the processor follows (cpu_bus_switch()). */
static const device_config_t p4b_config[] = {
    // clang-format off
    {
        .name        = "jumperfree",
        .description = "JumperFree mode (JEN)",
        .type        = CONFIG_BINARY,
        .default_int = 0
    },
    { .name = "", .description = "", .type = CONFIG_END }
    // clang-format on
};

const device_t p4b_device = {
    .name          = "ASUS P4B",
    .internal_name = "p4b_device",
    .flags         = 0,
    .local         = 0,
    .init          = NULL,
    .close         = NULL,
    .reset         = NULL,
    .available     = NULL,
    .speed_changed = NULL,
    .force_redraw  = NULL,
    .config        = p4b_config
};

int
machine_at_p4b_init(const machine_t *model)
{
    static const uint8_t slots[6][5] = {
        { 0x09, 6, 7, 8, 5 }, { 0x0a, 7, 8, 5, 6 }, { 0x0b, 8, 5, 6, 7 },
        { 0x0c, 5, 6, 7, 8 }, { 0x0d, 6, 7, 8, 5 }, { 0x0e, 3, 4, 1, 2 }
    };
    int ret;

    ret = bios_load_linear("roms/machines/p4b/p4b1013.004",
                           0x000c0000, 262144, 0);

    if (bios_only || !ret)
        return ret;

    machine_at_ich2_t ich2 = machine_at_ich2_common_init(model, &i845_device, slots, 6);

    {
        /* The ICH2's I/O APIC, which the BIOS's MADT lists (ID 2): ISA IRQs
           on 0-15, PIRQA-H on 16-23; the processor's local APIC with it. */
        static const ioapic_legacy_irq_routing_t ich2_irq_routing = {
            .irq_to_intin  = IOAPIC_LEGACY_IRQ_ROUTE_ISA,
            .pirq_to_intin = IOAPIC_PIRQ_ROUTE_ICH2
        };
        void *ioapic = device_add(&ioapic_ich2_device);

        ioapic_set_legacy_irq_routing(ioapic, &ich2_irq_routing);
        /* Its BIOS steers SCI to IRQ 22 (ACPI_CNTL 16h), an input of this one. */
        ich2_set_ioapic(ich2.sb, ioapic);
    }

    device_add_params(&w83977_device, (void *) (W83627HF | W83977_AMI | W83977_NO_NVR));
    void *hwm = device_add(&as99127f_device);
    lm78_set_cpu_vid(hwm);
    machine_asus_jen(hwm, NULL, 0);
    /* The CK-408 clock synthesizer at SMBus 69h: the BIOS reads it, sets its
       byte count to 23 and writes all its bytes back at every POST; in
       JumperFree mode it programs the CPU clock (M/N), which the processor
       follows at its own multiplier. */
    ics950227_set_bus_hook(device_add(&ics950227_device), cpu_bus_switch);
    /* The two-digit POST code display the BIOS drives at SMBus 2Bh. */
    device_add(&asus_postled_device);
    /* The FWH's GPI[3:0] are the ratio switches: the boot block (F000:6E10)
       takes the ICH2's FREQ_STRAP from them, inverted, through a table, and
       when it differs writes it and resets through a routine that calls on
       its ROM stack and returns into F000:0BD6, never reaching CF9h. With
       all four low the table gives 1111b, FREQ_STRAP's own default, and the
       boot block never resets (with GPI unanswered it wanted 0000b: every
       warm boot after an OS restart stopped in the flash's ESCD block). */
    sst_flash_set_fwh_gpi(0x10);

    if (sound_card_current[0] == SOUND_INTERNAL)
        device_add(machine_get_snd_device(machine));

    return ret;
}

/* Beige: the QDI P6I845/P2I (PlatiniX 2I), Intel 845 (SDR) + ICH2, Socket
   478: Winbond W83627HF Super I/O with its hardware monitor, AD1881A codec,
   the ICH2's LAN controller, an SB-Link header and one ISA slot behind an
   ITE IT8888F PCI-to-ISA bridge (device 06h on the hub bridge's bus). The
   BIOS clears the ICH2's HIDE_ISA, turns the bridge's subtractive decode on
   and hides it again; it routes every DMA channel to PC/PCI (PCI_DMA_CFG
   5455h), for the bridge and the header. It describes no I/O APIC. */
static const device_config_t p6i845p2i_config[] = {
    // clang-format off
    {
        .name           = "bios",
        .description    = "BIOS Version",
        .type           = CONFIG_BIOS,
        .default_string = "p2i_v20",
        .default_int    = 0,
        .file_filter    = NULL,
        .spinner        = { 0 },
        .selection      = { { 0 } },
        .bios           = {
            {
                .name          = "Award Modular BIOS v6.00PG - Revision V2.0SLCP",
                .internal_name = "p2i_v20",
                .bios_type     = BIOS_NORMAL,
                .files_no      = 1,
                .local         = 0,
                .size          = 262144,
                .files         = { "roms/machines/p6i845p2i/P2i_v20.bin", "" }
            },
            {
                .name          = "Award Modular BIOS v6.00PG - Revision V1.1SLCP",
                .internal_name = "p2i_v11",
                .bios_type     = BIOS_NORMAL,
                .files_no      = 1,
                .local         = 0,
                .size          = 262144,
                .files         = { "roms/machines/p6i845p2i/P2i_v11.bin", "" }
            },
            { .files_no = 0 }
        },
    },
    { .name = "", .description = "", .type = CONFIG_END }
    // clang-format on
};

const device_t p6i845p2i_device = {
    .name          = "QDI P6I845/P2I (PlatiniX 2I)",
    .internal_name = "p6i845p2i",
    .flags         = 0,
    .local         = 0,
    .init          = NULL,
    .close         = NULL,
    .reset         = NULL,
    .available     = NULL,
    .speed_changed = NULL,
    .force_redraw  = NULL,
    .config        = p6i845p2i_config
};

int
machine_at_p6i845p2i_init(const machine_t *model)
{
    static const uint8_t slots[5][5] = {
        { 0x09, 6, 7, 8, 5 }, { 0x0a, 7, 8, 5, 6 }, { 0x0b, 8, 5, 6, 7 },
        { 0x0c, 5, 6, 7, 8 }, { 0x0d, 6, 7, 8, 5 }
    };
    int         ret = 0;
    const char *fn;
    void       *isa;

    /* No ROMs available */
    if (!device_available(model->device))
        return ret;

    device_context(model->device);
    fn  = device_get_bios_file(machine_get_device(machine), device_get_config_bios("bios"), 0);
    ret = bios_load_linear(fn, 0x000c0000, 262144, 0);
    device_context_restore();

    if (bios_only || !ret)
        return ret;

    machine_at_ich2_t ich2 = machine_at_ich2_common_init(model, &i845_device, slots, 5);

    pci_register_bus_slot(ich2.hub_bus, 0x06, PCI_CARD_BRIDGE, 0, 0, 0, 0);
    isa = device_add(&it8888_device);
    it8888_set_hidden_hook(isa, ich2_isa_bridge_hidden, ich2.sb);
    it8888_set_subtractive_hook(isa, ich2_set_isa_subtractive, ich2.sb);

    /* The ICH2's LAN controller: device 08h, INTA# on PIRQE. */
    pci_register_bus_slot(ich2.hub_bus, 0x08, PCI_CARD_NETWORK, 5, 6, 7, 8);
    if ((net_cards_conf[0].device_num == NET_INTERNAL) && machine_get_net_device(machine))
        device_add(machine_get_net_device(machine));

    /* Its hardware monitor is at the Super I/O's logical device Bh. */
    device_add_params(&w83977_device, (void *) (W83627HF | W83977_AMI | W83977_NO_NVR));

    if (sound_card_current[0] == SOUND_INTERNAL)
        device_add(machine_get_snd_device(machine));

    return ret;
}

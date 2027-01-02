/*
 * Beige experimental NEC PC-98 C-bus machine definitions.
 *
 * The machines here are built like the PC-9801VX, the PC-9801DA or the
 * PC-9821Ap2 and differ from them by their processor, their firmware and the
 * features of their model (pc98_rom.h), so one entry point serves them all.
 * The video device of a machine carries its model.  The shared motherboard
 * initialization lives in m_pc98.c.
 */
#include <stdint.h>
#include <beige/beige.h>
#include <beige/device.h>
#include <beige/chipset.h>
#include <beige/m_pc98.h>
#include <beige/nec_pc98.h>
#include <beige/machine.h>
#include <beige/pci.h>
#include <beige/thread.h>
#include <beige/timer.h>
#include <beige/network.h>
#include <beige/pc98_rom.h>
#include <beige/vid_pc98.h>
#include <beige/sound.h>

#define PC98_ODD_LINES                                            \
    {                                                             \
        .name        = "odd_line_brightness",                     \
        .description = "Odd raster brightness (200-line mode)",   \
        .type        = CONFIG_SELECTION,                          \
        .default_int = 0,                                         \
        .selection   = {                                          \
            { .description = "0% (black)", .value = 0   },        \
            { .description = "25%",        .value = 25  },        \
            { .description = "50%",        .value = 50  },        \
            { .description = "75%",        .value = 75  },        \
            { .description = "100%",       .value = 100 },        \
            { .description = ""                         }         \
        }                                                         \
    }

/* The machines with DIP switches on the front panel. */
static const device_config_t pc98_switch_config[] = {
    // clang-format off
    {
        .name        = "floppy_fixed_ports",
        .description = "Floppy port switching (SW3-1)",
        .type        = CONFIG_SELECTION,
        .default_int = 0,
        .selection   = {
            { .description = "Automatic port exchange", .value = 0 },
            { .description = "Fixed port range",        .value = 1 },
            { .description = ""                                    }
        }
    },
    {
        .name        = "floppy_startup_density",
        .description = "Floppy density preference (SW3-2)",
        .type        = CONFIG_SELECTION,
        .default_int = PC98_FLOPPY_DENSITY_AUTO,
        .selection   = {
            { .description = "From configured drives", .value = PC98_FLOPPY_DENSITY_AUTO },
            { .description = "1 MB (2HD)",             .value = PC98_FLOPPY_DENSITY_HD   },
            { .description = "640 KB (2DD)",           .value = PC98_FLOPPY_DENSITY_DD   },
            { .description = ""                                                          }
        }
    },
    PC98_ODD_LINES,
    {
        .name        = "gdc_clock_fast",
        .description = "Graphics GDC clock (SW2-8)",
        .type        = CONFIG_SELECTION,
        .default_int = 0,
        .selection   = {
            { .description = "2.5 MHz", .value = 0 },
            { .description = "5 MHz",   .value = 1 },
            { .description = ""                    }
        }
    },
    { .name = "", .description = "", .type = CONFIG_END }
    // clang-format on
};

/* The DX: the DA's front panel, without its clock switch. */
static const device_config_t pc9801dx_config[] = {
    // clang-format off
    {
        .name        = "initialize_memory_switch",
        .description = "Initialize memory switch on boot (SW3)",
        .type        = CONFIG_BINARY,
        .default_int = 0
    },
    {
        .name        = "onboard_sound",
        .description = "Onboard FM sound (SW7)",
        .type        = CONFIG_BINARY,
        .default_int = 1
    },
    PC98_ODD_LINES,
    { .name = "", .description = "", .type = CONFIG_END }
    // clang-format on
};

static const device_config_t pc98_sound_config[] = {
    // clang-format off
    {
        .name        = "onboard_sound",
        .description = "Onboard FM sound",
        .type        = CONFIG_BINARY,
        .default_int = 1
    },
    PC98_ODD_LINES,
    { .name = "", .description = "", .type = CONFIG_END }
    // clang-format on
};

static const device_config_t pc98_plain_config[] = {
    // clang-format off
    PC98_ODD_LINES,
    { .name = "", .description = "", .type = CONFIG_END }
    // clang-format on
};

#define PC98_MACHINE_DEVICE(var, label, options) \
    const device_t var##_device = {              \
        .name          = label,                  \
        .internal_name = #var,                   \
        .flags         = 0,                      \
        .local         = 0,                      \
        .init          = NULL,                   \
        .close         = NULL,                   \
        .reset         = NULL,                   \
        .available     = NULL,                   \
        .speed_changed = NULL,                   \
        .force_redraw  = NULL,                   \
        .config        = options                 \
    }

PC98_MACHINE_DEVICE(pc9801f, "NEC PC-9801F", pc98_switch_config);
PC98_MACHINE_DEVICE(pc9801vm, "NEC PC-9801VM", pc98_switch_config);
PC98_MACHINE_DEVICE(pc9801uv2, "NEC PC-9801UV2", pc98_switch_config);
PC98_MACHINE_DEVICE(pc9801ux, "NEC PC-9801UX", pc98_switch_config);
PC98_MACHINE_DEVICE(pc9801rs, "NEC PC-9801RS", pc98_switch_config);
PC98_MACHINE_DEVICE(pc9801dx, "NEC PC-9801DX", pc9801dx_config);
PC98_MACHINE_DEVICE(pc9801fs, "NEC PC-9801FS", pc98_sound_config);
PC98_MACHINE_DEVICE(pc9801us, "NEC PC-9801US", pc98_sound_config);
PC98_MACHINE_DEVICE(pc9801bx2, "NEC PC-9801BX2", pc98_plain_config);
PC98_MACHINE_DEVICE(pc9821as, "NEC PC-9821As", pc98_plain_config);
PC98_MACHINE_DEVICE(pc9821ce, "NEC PC-9821Ce", pc98_plain_config);
PC98_MACHINE_DEVICE(pc286vs, "Epson PC-286VS", pc98_switch_config);
PC98_MACHINE_DEVICE(pc386m, "Epson PC-386M", pc98_switch_config);
PC98_MACHINE_DEVICE(pc9801_1982, "NEC PC-9801", pc98_switch_config);
PC98_MACHINE_DEVICE(pc9821ce2, "NEC PC-9821Ce2", pc98_plain_config);
PC98_MACHINE_DEVICE(pc9821xa16, "NEC PC-9821Xa16", pc98_plain_config);
PC98_MACHINE_DEVICE(pc9821ra266, "NEC PC-9821Ra266", pc98_plain_config);
PC98_MACHINE_DEVICE(pc9821ra333, "NEC PC-9821Ra333", pc98_plain_config);
PC98_MACHINE_DEVICE(pc9821ra20, "NEC PC-9821Ra20", pc98_plain_config);

static const device_t pc98_cbus_motherboard_device = {
    .name          = "NEC PC-98 motherboard",
    .internal_name = "pc98_cbus_motherboard",
    .flags         = DEVICE_ONBOARD | DEVICE_CBUS,
    .local         = 0,
    .init          = pc98_mb_init,
    .close         = pc98_mb_close,
    .reset         = pc98_mb_reset,
    .available     = NULL,
    .speed_changed = NULL,
    .force_redraw  = NULL,
    .config        = NULL
};

int
machine_pc98_cbus_init(const machine_t *model)
{
    const pc98_model_t type = (pc98_model_t) model->vid_device->local;

    if (!pc9801_video_firmware_available_for_model(type))
        return 0;
    if (bios_only)
        return 1;

    /* The chipset's ROM windows go below the video and onboard IDE mappings. */
    nec_pc98_t *chipset = (nec_pc98_t *) device_add_params(&pc98_cbus_chipset_device, (void *) (uintptr_t) type);
    if (!chipset)
        return 0;
    if (pc98_has(type, PC98_FEAT_PCI)) {
        const int ra20  = (type == PC98_MODEL_RA20);
        const int p6    = ra20 || (type == PC98_MODEL_RA266) || (type == PC98_MODEL_RA333);

        pci_init(PCI_CONFIG_TYPE_1);
        pci_register_slot(0x00, PCI_CARD_NORTHBRIDGE, 0, 0, 0, 0);
        pci_register_slot(0x06, PCI_CARD_SOUTHBRIDGE, 0, 0, 0, 0);
        pci_register_slot(0x07, PCI_CARD_BRIDGE, 0, 0, 0, 0);
        pci_register_slot(0x08, PCI_CARD_VIDEO, 3, 4, 1, 2);
        /* The Ras have the network chip here: their BIOS tests it. */
        pci_register_slot(0x0b, p6 ? PCI_CARD_NETWORK : PCI_CARD_NORMAL, 1, 2, 3, 4);
        pci_register_slot(0x0c, PCI_CARD_NORMAL, 2, 3, 4, 1);
        if (p6)
            pci_register_slot(0x0d, PCI_CARD_NORMAL, 3, 4, 1, 2);
        device_add(p6 ? &i440fx_device : &i430hx_device);
        device_add((p6 && !ra20) ? &pc98_pci_ra_device : &pc98_pci_device);
    }
    void *video = device_add(model->vid_device);
    if (!video)
        return 0;
    nec_pc98_attach_video(chipset, video);
    void *motherboard = device_add_params(&pc98_cbus_motherboard_device, chipset);
    if (pc98_has(type, PC98_FEAT_EXT_IO) && !pc98_has(type, PC98_FEAT_PCI))
        device_add((type == PC98_MODEL_BX2) ? &pc9801bx2_cache_device :
                   (type == PC98_MODEL_CE) ? &pc9821ce_cache_device :
                   (type == PC98_MODEL_CE2) ? &pc9821_cache_device : &pc9821as_cache_device);
    if (type == PC98_MODEL_CE)
        device_add_params(&pc9821ce_cfg_device, chipset);
    else if (type == PC98_MODEL_AS)
        device_add_params(&pc9821as_cfg_device, chipset);
    if (model->ide_device)
        device_add(model->ide_device);
    if (model->net_device && (net_cards_conf[0].device_num == NET_INTERNAL))
        device_add(model->net_device);

    if (pc98_board(type) == PC98_MODEL_DA) {
        /* The 26K sound is on the board, and the switch disconnects it. */
        sound_card_current[0] = SOUND_INTERNAL;
        if (machine_get_config_int("onboard_sound")) {
            pc98_26k_set_internal_irq(3);
            machine_snd = device_add(model->snd_device);
            if (motherboard != NULL) {
                pc98_26k_set_internal_bios(!!(pc98_mb_sdip(motherboard, 0) & 0x02u));
                if (type == PC98_MODEL_US)
                    pc98_26k_set_internal_enabled(!(pc98_mb_sdip(motherboard, 4) & 0x20u));
            }
        }
    } else if (model->snd_device != NULL) {
        sound_card_current[0] = SOUND_INTERNAL;
        machine_snd           = device_add(model->snd_device);
    }

    return 1;
}

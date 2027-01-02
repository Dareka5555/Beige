/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the Beige distribution.
 *
 *          The BIOS versions of the PCI and AGP Matrox cards that can be
 *          chosen: the card's own, and what its chip held after each of
 *          Matrox's BIOS updates. An updated BIOS keeps the data of the card
 *          it was made on; where that is not the default card, it is named.
 *
 *          Copyright 2027 Beige contributors.
 */
#ifndef EMU_VID_MGA_BIOS_H
#define EMU_VID_MGA_BIOS_H

#define MGA_BIOS_DIR "roms/video/matrox/updated/"

/* Display name, name in the configuration, file, size of the file */
#define MGA_BIOS(title, id, file, bytes) \
    {                                    \
        .name          = title,          \
        .internal_name = id,             \
        .bios_type     = BIOS_NORMAL,    \
        .files_no      = 1,              \
        .local         = 0,              \
        .size          = bytes,          \
        .flags         = 0,              \
        .files         = { file, "" }    \
    }

/* The option of a card, with one of the lists below */
#define MGA_BIOS_OPTION(...)                  \
    {                                         \
        .name           = "bios",             \
        .description    = "BIOS Version",     \
        .type           = CONFIG_BIOS,        \
        .default_string = "default",          \
        .default_int    = 0,                  \
        .file_filter    = NULL,               \
        .spinner        = { 0 },              \
        .bios           = {                   \
            __VA_ARGS__,                      \
            { .files_no = 0 }                 \
        }                                     \
    }

#define MGA_BIOS_LIST_MILLENNIUM \
    MGA_BIOS("V1.9, as the card came", "default", ROM_MILLENNIUM, 32768), \
    MGA_BIOS("V1.5 (838-4)", "v1.5_838-4", MGA_BIOS_DIR "millennium_v1.5_838-4.bin", 65536), \
    MGA_BIOS("V1.9 (838-9)", "v1.9_838-9", MGA_BIOS_DIR "millennium_v1.9_838-9.bin", 65536), \
    MGA_BIOS("V2.0 (838-10)", "v2.0_838-10", MGA_BIOS_DIR "millennium_v2.0_838-10.bin", 65536), \
    MGA_BIOS("V2.2 (838-12)", "v2.2_838-12", MGA_BIOS_DIR "millennium_v2.2_838-12.bin", 65536), \
    MGA_BIOS("V2.3 (838-13)", "v2.3_838-13", MGA_BIOS_DIR "millennium_v2.3_838-13.bin", 65536), \
    MGA_BIOS("V2.3H (838-13H), for Nanao 780iw monitors", "v2.3h_838-13h", MGA_BIOS_DIR "millennium_v2.3h_838-13h.bin", 65536), \
    MGA_BIOS("V2.4 (838-14)", "v2.4_838-14", MGA_BIOS_DIR "millennium_v2.4_838-14.bin", 65536), \
    MGA_BIOS("V2.5 (838-15)", "v2.5_838-15", MGA_BIOS_DIR "millennium_v2.5_838-15.bin", 65536), \
    MGA_BIOS("V2.7 (838-17)", "v2.7_838-17", MGA_BIOS_DIR "millennium_v2.7_838-17.bin", 65536), \
    MGA_BIOS("V2.7 (838-17) (written by update 3.10)", "v2.7_838-17_update-3.10", MGA_BIOS_DIR "millennium_v2.7_838-17_update-3.10.bin", 65536), \
    MGA_BIOS("V2.8 (838-18)", "v2.8_838-18", MGA_BIOS_DIR "millennium_v2.8_838-18.bin", 65536), \
    MGA_BIOS("V2.9 (838-19)", "v2.9_838-19", MGA_BIOS_DIR "millennium_v2.9_838-19.bin", 65536), \
    MGA_BIOS("V3.0 (838-20)", "v3.0_838-20", MGA_BIOS_DIR "millennium_v3.0_838-20.bin", 65536), \
    MGA_BIOS("V3.0 (838-20), IS-STORM rev 2", "v3.0_838-20_is-storm-rev2", MGA_BIOS_DIR "millennium_v3.0_838-20_is-storm-rev2.bin", 65536), \
    MGA_BIOS("V3.0 (838-20), rev 2, 2 MB", "v3.0_838-20_rev2-2mb", MGA_BIOS_DIR "millennium_v3.0_838-20_rev2-2mb.bin", 65536), \
    MGA_BIOS("V3.0 (838-20), rev 2, 4 MB", "v3.0_838-20_rev2-4mb", MGA_BIOS_DIR "millennium_v3.0_838-20_rev2-4mb.bin", 65536), \
    MGA_BIOS("V3.0 (838-20), rev 3", "v3.0_838-20_rev3", MGA_BIOS_DIR "millennium_v3.0_838-20_rev3.bin", 65536), \
    MGA_BIOS("V3.0 (838-20), rev A", "v3.0_838-20_rev-a", MGA_BIOS_DIR "millennium_v3.0_838-20_rev-a.bin", 65536), \
    MGA_BIOS("V3.0 (838-20), rev B", "v3.0_838-20_rev-b", MGA_BIOS_DIR "millennium_v3.0_838-20_rev-b.bin", 65536)

#define MGA_BIOS_LIST_MYSTIQUE \
    MGA_BIOS("V1.2, as the card came", "default", ROM_MYSTIQUE, 32768), \
    MGA_BIOS("V1.2 (858-2)", "v1.2_858-2", MGA_BIOS_DIR "mystique_v1.2_858-2.bin", 32768), \
    MGA_BIOS("V1.3 (858-3)", "v1.3_858-3", MGA_BIOS_DIR "mystique_v1.3_858-3.bin", 32768), \
    MGA_BIOS("V1.4 (858-4)", "v1.4_858-4", MGA_BIOS_DIR "mystique_v1.4_858-4.bin", 32768), \
    MGA_BIOS("V1.5 (858-5)", "v1.5_858-5", MGA_BIOS_DIR "mystique_v1.5_858-5.bin", 32768), \
    MGA_BIOS("V1.6 (858-6)", "v1.6_858-6", MGA_BIOS_DIR "mystique_v1.6_858-6.bin", 32768), \
    MGA_BIOS("V1.7 (858-7)", "v1.7_858-7", MGA_BIOS_DIR "mystique_v1.7_858-7.bin", 32768), \
    MGA_BIOS("V1.8 (858-8)", "v1.8_858-8", MGA_BIOS_DIR "mystique_v1.8_858-8.bin", 32768)

#define MGA_BIOS_LIST_MYSTIQUE_220 \
    MGA_BIOS("V1.5, as the card came", "default", ROM_MYSTIQUE_220, 32768), \
    MGA_BIOS("V1.0 (861-0)", "v1.0_861-0", MGA_BIOS_DIR "mystique-220_v1.0_861-0.bin", 131072), \
    MGA_BIOS("V1.6 (858-6)", "v1.6_858-6", MGA_BIOS_DIR "mystique-220_v1.6_858-6.bin", 131072), \
    MGA_BIOS("V1.7 (858-7)", "v1.7_858-7", MGA_BIOS_DIR "mystique-220_v1.7_858-7.bin", 131072), \
    MGA_BIOS("V1.8 (858-8)", "v1.8_858-8", MGA_BIOS_DIR "mystique-220_v1.8_858-8.bin", 131072), \
    MGA_BIOS("V1.8 (858-8) (written by update 3.43)", "v1.8_858-8_update-3.43", MGA_BIOS_DIR "mystique-220_v1.8_858-8_update-3.43.bin", 131072), \
    MGA_BIOS("V1.8 (858-8), 60-90 MHz card", "v1.8_858-8_60-90mhz", MGA_BIOS_DIR "mystique-220_v1.8_858-8_60-90mhz.bin", 131072), \
    MGA_BIOS("V1.8 (858-8), 644-03", "v1.8_858-8_644-03", MGA_BIOS_DIR "mystique-220_v1.8_858-8_644-03.bin", 131072)

#define MGA_BIOS_LIST_MILLENNIUM_II \
    MGA_BIOS("V1.1, as the card came", "default", ROM_MILLENNIUM_II, 32768), \
    MGA_BIOS("V1.1 (859-1)", "v1.1_859-1", MGA_BIOS_DIR "millennium-ii-pci_v1.1_859-1.bin", 32768), \
    MGA_BIOS("V1.2 (859-2)", "v1.2_859-2", MGA_BIOS_DIR "millennium-ii-pci_v1.2_859-2.bin", 32768), \
    MGA_BIOS("V1.3 (859-3)", "v1.3_859-3", MGA_BIOS_DIR "millennium-ii-pci_v1.3_859-3.bin", 32768), \
    MGA_BIOS("V1.4 (859-4)", "v1.4_859-4", MGA_BIOS_DIR "millennium-ii-pci_v1.4_859-4.bin", 32768), \
    MGA_BIOS("V1.5 (859-5)", "v1.5_859-5", MGA_BIOS_DIR "millennium-ii-pci_v1.5_859-5.bin", 32768), \
    MGA_BIOS("V1.5 (859-5), 8 MB card", "v1.5_859-5_8mb", MGA_BIOS_DIR "millennium-ii-pci_v1.5_859-5_8mb.bin", 32768)

#define MGA_BIOS_LIST_MILLENNIUM_II_AGP \
    MGA_BIOS("V1.4, as the card came", "default", ROM_MILLENNIUM_II_AGP, 32768), \
    MGA_BIOS("V1.0 (865-0)", "v1.0_865-0", MGA_BIOS_DIR "millennium-ii-agp_v1.0_865-0.bin", 65536), \
    MGA_BIOS("V1.1 (865-1)", "v1.1_865-1", MGA_BIOS_DIR "millennium-ii-agp_v1.1_865-1.bin", 65536), \
    MGA_BIOS("V1.2 (865-2)", "v1.2_865-2", MGA_BIOS_DIR "millennium-ii-agp_v1.2_865-2.bin", 65536), \
    MGA_BIOS("V1.3 (865-3)", "v1.3_865-3", MGA_BIOS_DIR "millennium-ii-agp_v1.3_865-3.bin", 65536), \
    MGA_BIOS("V1.4 (865-4)", "v1.4_865-4", MGA_BIOS_DIR "millennium-ii-agp_v1.4_865-4.bin", 65536), \
    MGA_BIOS("V1.4 (865-4) (written by update 3.42)", "v1.4_865-4_update-3.42", MGA_BIOS_DIR "millennium-ii-agp_v1.4_865-4_update-3.42.bin", 65536), \
    MGA_BIOS("V1.4 (865-4) (written by update 3.43)", "v1.4_865-4_update-3.43", MGA_BIOS_DIR "millennium-ii-agp_v1.4_865-4_update-3.43.bin", 65536), \
    MGA_BIOS("V1.4 (865-4), Compaq", "v1.4_865-4_compaq", MGA_BIOS_DIR "millennium-ii-agp_v1.4_865-4_compaq.bin", 65536)

#define MGA_BIOS_LIST_PRODUCTIVA_G100 \
    MGA_BIOS("V1.4, as the card came", "default", ROM_G100, 32768), \
    MGA_BIOS("V1.1 (874-1)", "v1.1_874-1", MGA_BIOS_DIR "productiva-g100_v1.1_874-1.bin", 32768), \
    MGA_BIOS("V1.3 (874-3)", "v1.3_874-3", MGA_BIOS_DIR "productiva-g100_v1.3_874-3.bin", 32768), \
    MGA_BIOS("V1.4 (874-4)", "v1.4_874-4", MGA_BIOS_DIR "productiva-g100_v1.4_874-4.bin", 32768), \
    MGA_BIOS("V1.5 (874-5)", "v1.5_874-5", MGA_BIOS_DIR "productiva-g100_v1.5_874-5.bin", 32768), \
    MGA_BIOS("V1.6 (874-6)", "v1.6_874-6", MGA_BIOS_DIR "productiva-g100_v1.6_874-6.bin", 32768)

#define MGA_BIOS_LIST_MGA_G200_AGP \
    MGA_BIOS("V1.7, as the card came", "default", ROM_G200_AGP, 32768), \
    MGA_BIOS("V1.5 (879-5)", "v1.5_879-5", MGA_BIOS_DIR "g200-agp_v1.5_879-5.bin", 32768), \
    MGA_BIOS("V1.6 (879-6)", "v1.6_879-6", MGA_BIOS_DIR "g200-agp_v1.6_879-6.bin", 32768), \
    MGA_BIOS("V2.2 (900-22)", "v2.2_900-22", MGA_BIOS_DIR "g200-agp_v2.2_900-22.bin", 32768), \
    MGA_BIOS("V2.3 (900-23)", "v2.3_900-23", MGA_BIOS_DIR "g200-agp_v2.3_900-23.bin", 32768), \
    MGA_BIOS("V2.6 (900-26)", "v2.6_900-26", MGA_BIOS_DIR "g200-agp_v2.6_900-26.bin", 32768), \
    MGA_BIOS("V2.7A (900-27A)", "v2.7a_900-27a", MGA_BIOS_DIR "g200-agp_v2.7a_900-27a.bin", 32768), \
    MGA_BIOS("V3.1 (900-31)", "v3.1_900-31", MGA_BIOS_DIR "g200-agp_v3.1_900-31.bin", 32768)

#endif /*EMU_VID_MGA_BIOS_H*/

/*
 * Beige    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the Beige distribution.
 *
 *          The writable BIOS chip of the PCI and AGP Matrox cards
 *          (vid_mga_rom.c).
 *
 *          Copyright 2027 Beige contributors.
 */
#ifndef EMU_VID_MGA_ROM_H
#define EMU_VID_MGA_ROM_H

/* The chips: parallel flash up to the Millennium II, serial EEPROM from the G100 on. */
enum {
    MGA_ROM_M28F256,    /* ST, 32 KB, 12 V programming */
    MGA_ROM_M28F512,    /* ST, 64 KB, 12 V programming */
    MGA_ROM_AM28F512,   /* AMD, 64 KB, 12 V programming */
    MGA_ROM_TMS28F010B, /* TI, 128 KB, 12 V programming, in two banks */
    MGA_ROM_AT29C257,   /* Atmel, 32 KB, 64-byte pages */
    MGA_ROM_35560       /* ST, 32 KB serial */
};

typedef struct mga_rom_t mga_rom_t;

/* name: the card's, for the file in the nvr folder that keeps a changed chip. image: the
   BIOS the card came with. Call it after the card's other mappings are added: the ROM
   window wins over the frame buffer's where both are. */
extern mga_rom_t     *mga_rom_init(int chip, const char *name, const uint8_t *image, uint32_t image_len);
extern void           mga_rom_close(mga_rom_t *dev);
extern void           mga_rom_map(mga_rom_t *dev, uint32_t base, uint32_t size); /* size 0: not mapped */
extern void           mga_rom_write_enable(mga_rom_t *dev, int enable);          /* eepromwt */
extern void           mga_rom_protect(mga_rom_t *dev, int protect);              /* the board's switch */
extern int            mga_rom_protected(const mga_rom_t *dev);
extern void           mga_rom_set_bank(mga_rom_t *dev, int bank);                /* the 128 KB chip's A16 */
extern const uint8_t *mga_rom_data(const mga_rom_t *dev);

#endif /*EMU_VID_MGA_ROM_H*/

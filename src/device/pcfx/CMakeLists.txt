#
# Beige    A hypervisor and IBM PC system emulator that specializes in
#          running old operating systems and software designed for IBM
#          PC systems and compatibles from 1981 through fairly recent
#          system designs based on the PCI bus.
#
#          This file is part of the Beige distribution.
#
#          CMake build script.
#
# Authors: Marcos Alves, <xeon4d@gmail.com>
#
#          Copyright 2027 Marcos Alves.
#


# The PC-FXGA's computer: a PC-FX, from pcfxemu (Mednafen's PC-FX module).
# Only pcfx_core.h is for the rest of Beige: never add this folder to the
# include paths, its timer.h and others have the names of Beige's.
add_library(pcfx OBJECT
    pcfx_core.c
    mednafen/hw_cpu/v810/v810_cpu.c
    mednafen/hw_cpu/v810/v810_fp_ops.c
    mednafen/hw_cpu/v810/v810_ktrace.c
    mednafen/hw_sound/pce_psg/pce_psg.c
    mednafen/hw_video/huc6270/vdc_video.c
    mednafen/mednafen-endian.c
    mednafen/pcfx/huc6273.c
    mednafen/pcfx/idct.c
    mednafen/pcfx/input.c
    mednafen/pcfx/interrupt.c
    mednafen/pcfx/jrevdct.c
    mednafen/pcfx/king.c
    mednafen/pcfx/pcfx_env.c
    mednafen/pcfx/rainbow.c
    mednafen/pcfx/rainbow_accurate.c
    mednafen/pcfx/rainbow_fast.c
    mednafen/pcfx/soundbox.c
    mednafen/pcfx/timer.c
    mednafen/settings.c
    mednafen/sound/raw_audio.c
)
target_compile_definitions(pcfx PRIVATE
    LSB_FIRST WANT_32BPP WANT_STEREO_SOUND WANT_PCFX_EMU HAVE_LROUND
    PCFX_V810_ACCURATE_ONLY=1
    HAVE_HUC6273 # the cards' 3D chip
    PCFX_WIN32 # what a frontend has, here for interlaced pictures: video_blit.h
    PCFX_WASM  # no settings from the environment
)
target_include_directories(pcfx BEFORE PRIVATE
    . mednafen mednafen/pcfx mednafen/sound mednafen/video mednafen/hw_cpu
    mednafen/hw_sound
)
target_compile_options(pcfx PRIVATE
    -include ${CMAKE_CURRENT_SOURCE_DIR}/names.h
    -fno-strict-aliasing -Wno-unused -Wno-unused-parameter -Wno-sign-compare
)
target_link_libraries(Beige pcfx)

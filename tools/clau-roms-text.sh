#!/bin/sh
# ROMS.txt for a package: where that system's build looks for the ROM set.
#
#   tools/clau-roms-text.sh <windows|linux|macos>
#
# Keep it with plat_init_rom_paths() (src/qt/qt_platform.cpp) and README.md's table;
# Haiku's text is in tools/haiku-package.sh.
set -eu
more=
case ${1:-} in
windows)
    user='%LOCALAPPDATA%\Beige\roms' all='%PROGRAMDATA%\Beige\roms' beside=Beige.exe
    more='Type %LOCALAPPDATA% in Explorer'\''s address bar to get there, then make the folder Beige and in it roms.' ;;
linux)
    user='~/.local/share/Beige/roms' all='/usr/local/share/Beige/roms' beside='the AppImage'
    more='With XDG_DATA_HOME or XDG_DATA_DIRS set, Beige/roms is looked for in those folders instead.
Upper and lower case matter: "Beige" and "roms".' ;;
macos)
    user='~/Library/Application Support/Beige/roms' all='/Library/Application Support/Beige/roms' beside=Beige.app
    more='In Finder, Go > Go to Folder... opens ~/Library/Application Support.
Use the first one: macOS can run a downloaded app from another place, and then a folder next to it is not seen.' ;;
*)
    sed -n '2,7p' "$0" >&2
    exit 1 ;;
esac
cat <<EOF
Beige needs its ROM set, which is not included. Get it from

    https://github.com/BeigeEmu/Beige-romset

and extract it into this folder (create it if it is not there):

    $user

so that "machines", "video" and the set's other folders are directly in it.

These work too:

    $all    for every user
    a folder named "roms" next to $beside

$more
EOF

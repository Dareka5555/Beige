#!/bin/bash
#
# Packages a Haiku build of Beige as an .hpkg, and a development build as a .zip too.
#
#   tools/haiku-package.sh <qt|native> <build dir> [output dir]
#
# PKGREV sets the package revision (default 1). BEIGE_RELEASE=1 packages a
# release: the version is CMakeLists.txt's alone (BEIGE_VERSION: a weekly's), and only the .hpkg is made
# (owner, 2026-12-22).
#
# Runs on Haiku. The .hpkg's dependencies are worked out from the libraries
# the binary links to: each one is looked up in /boot/system/lib and its
# owning package (the SYS:PACKAGE attribute that packagefs sets) becomes a
# requirement.
#
# The Qt build is packaged as "beige", the native Be API build as
# "beige_native". Each has a program name, folder, command and Deskbar entry of
# its own, so both can be installed together: no file may be in both packages.

set -euo pipefail

die() { echo "haiku-package: $*" >&2; exit 1; }

[ $# -ge 2 ] || die "usage: $0 <qt|native> <build dir> [output dir]"
variant=$1
build=$(cd "$2" && pwd)
out=${3:-$PWD/dist}
src=$(cd "$(dirname "$0")/.." && pwd)

case $variant in
    qt)     pkg=beige;        app=Beige;          cmd=Beige;        ui="Qt 6 user interface" ;;
    native) pkg=beige_native; app="Beige Native"; cmd=Beige_native; ui="native Haiku (Be API) user interface" ;;
    *)      die "variant must be qt or native" ;;
esac

[ "$(uname -s)" = Haiku ] || die "run this on Haiku"
bin=$build/src/Beige
[ -x "$bin" ] || die "no binary at $bin"
arch=$(getarch 2>/dev/null || uname -m)

# The version from CMakeLists.txt (0.3.3), then ~git<date> because these are development
# builds of that version (in Haiku's version order "~" sorts first); a release
# (BEIGE_RELEASE=1) is the version alone.
base=$(sed -n '/^project(Beige/,/)/s/^ *VERSION \([0-9.]*\).*/\1/p' "$src/CMakeLists.txt")
[ -n "$base" ] || die "could not read the version from CMakeLists.txt"
# BEIGE_DATE / BEIGE_COMMIT: for a copy of the tree without .git (tools/haiku-vm-build.sh).
date=${BEIGE_DATE:-$(git -C "$src" log -1 --format=%cd --date=format:%Y%m%d 2>/dev/null || date +%Y%m%d)}
commit=${BEIGE_COMMIT:-$(git -C "$src" rev-parse --short=9 HEAD 2>/dev/null || echo unknown)}
version="${base}~git${date}"
[ "${BEIGE_RELEASE:-}" = 1 ] && version=${BEIGE_VERSION:-$base}
# The package revision: raise it (PKGREV=2 ...) for another release of the
# same version.
pkgrev=${PKGREV:-1}

work=$(mktemp -d /tmp/beige-package.XXXXXX)
trap 'rm -rf "$work"' EXIT

# --- dependencies ---------------------------------------------------------
requires=()
declare -A seen=() atleast=()
for lib in $(objdump -p "$bin" | awk '$1 == "NEEDED" { print $2 }'); do
    file=
    for dir in /boot/system/lib /boot/system/develop/lib; do
        if [ -e "$dir/$lib" ]; then file=$(readlink -f "$dir/$lib"); break; fi
    done
    [ -n "$file" ] || die "$lib: not found in /boot/system/lib"
    owner=$(catattr -d SYS:PACKAGE "$file" 2>/dev/null || true)
    [ -n "$owner" ] || die "$lib: $file isn't in a package"
    name=${owner%%-*}
    case $name in
        haiku|haiku_*) continue ;;   # the base system
    esac
    if [ -z "${seen[$name]:-}" ]; then
        seen[$name]=1
        requires+=("$name")
        # A program built with a newer GCC does not start with an older
        # libstdc++ ("CXXABI_1.3.15 not found"), so its version counts.
        if [ "$name" = gcc_syslibs ]; then
            libver=${owner#*-}
            atleast[$name]=${libver%-*}
        fi
    fi
done
# The Haiku it was built on is the oldest it is sure to run on: a build made on
# a nightly can use symbols that the last beta doesn't have.
haiku=$(catattr -d SYS:PACKAGE "$(readlink -f /boot/system/lib/libbe.so)" | sed 's/^haiku-//; s/-[0-9]*$//')
[ -n "$haiku" ] || die "could not read Haiku's version"
echo "==> $pkg $version-$pkgrev for Haiku $haiku or newer, requires: ${requires[*]:-(base system only)}${atleast[gcc_syslibs]:+ (gcc_syslibs ${atleast[gcc_syslibs]} or newer)}"

# --- package contents -----------------------------------------------------
root=$work/root
mkdir -p "$root/apps/$app" "$root/bin" "$root/data/deskbar/menu/Applications" \
         "$root/documentation/packages/$pkg"
cp "$bin" "$root/apps/$app/$app"
# The icon and signature attributes, from the resources the build added.
mimeset -f "$root/apps/$app/$app"
strip "$root/apps/$app/$app"
ln -s "../apps/$app/$app" "$root/bin/$cmd"
ln -s "../../../../apps/$app/$app" "$root/data/deskbar/menu/Applications/$app"
cp "$src/COPYING" "$root/documentation/packages/$pkg/"

zipnote=
[ "${BEIGE_RELEASE:-}" = 1 ] || zipnote="To use the .zip instead, install the libraries first:

    pkgman install ${requires[*]:-}

"
readme=$work/README-Haiku.txt
cat > "$readme" << EOF
Beige $version for Haiku $arch, $ui
Built from commit $commit (https://github.com/BeigeEmu/Beige).

Beige needs its ROM set, which isn't included. Get it from
https://github.com/BeigeEmu/Beige-romset and extract it into this folder
(create it if it is not there; upper and lower case matter):

    /boot/home/config/non-packaged/data/Beige/roms

so that "machines", "video" and the set's other folders are directly in it.
For every user of the system, this one works too:

    /boot/system/non-packaged/data/Beige/roms

The folder Beige is installed in can't be written to, so a "roms" folder next
to the program works only for a copy outside a package.

The .hpkg installs Beige in "/boot/system/apps/$app", adds it to the Deskbar
menu as "$app", with the command "$cmd" for the Terminal, and pulls in the
libraries it needs. Install it with

    pkgman install ./$pkg-$version-$pkgrev-$arch.hpkg

The Qt package (beige) and the native one (beige_native) can be installed
together. They share their settings, ROMs and machines: don't run the same
machine in both at once.

${zipnote}Keyboard capture: while the mouse is captured, the system shortcuts
(Command+F-keys, Ctrl+Tab and so on) go to the emulated machine when the
system has BWindow::SetKeyboardGrab(), which needs a patched Haiku; see
https://github.com/Xeon3D/Haiku-grab-patcher. On an unpatched system Beige
runs normally and those shortcuts stay with Haiku.
EOF
cp "$readme" "$root/documentation/packages/$pkg/"

{
    echo "name $pkg"
    echo "version $version-$pkgrev"
    echo "architecture $arch"
    echo "summary \"Emulator of x86-based machines ($ui)\""
    echo "description \"Beige is a low-level emulator of x86-based PCs from 1981 to the"
    echo "early 2000s. This build uses the $ui. Built from commit $commit."
    echo "The ROM set is not included: get it from https://github.com/BeigeEmu/Beige-romset and"
    echo "extract it into /boot/home/config/non-packaged/data/Beige/roms.\""
    echo "packager \"Xeon3D\""
    echo "vendor \"BeigeEmu\""
    # 88emu (the Sound Canvas, SOUNDCANVAS=ON by default) is GPLv3, so the build is.
    echo "licenses { \"GNU GPL v3\" }"
    echo "copyrights { \"2007-2026 the 86Box contributors, 2026 Beige\" }"
    echo "urls { \"https://github.com/BeigeEmu/Beige\" }"
    echo "provides {"
    echo "    $pkg = $version"
    echo "    cmd:$cmd = $version"
    echo "    app:$cmd = $version"
    echo "}"
    echo "requires {"
    echo "    haiku >= $haiku"
    for r in "${requires[@]}"; do echo "    $r${atleast[$r]:+ >= ${atleast[$r]}}"; done
    echo "}"
} > "$work/.PackageInfo"

mkdir -p "$out"
out=$(cd "$out" && pwd)   # package create and zip run in other directories
hpkg=$out/$pkg-$version-$pkgrev-$arch.hpkg
rm -f "$hpkg"
(cd "$root" && package create -q -i "$work/.PackageInfo" "$hpkg")

echo "==> $hpkg"
[ "${BEIGE_RELEASE:-}" = 1 ] && exit 0

zipdir=$work/zip/Beige
mkdir -p "$zipdir"
cp "$root/apps/$app/$app" "$src/COPYING" "$readme" "$zipdir/"
zip=$out/Beige-Haiku-$variant-$version-$arch.zip
rm -f "$zip"
(cd "$work/zip" && zip -qry "$zip" Beige)
echo "==> $zip"

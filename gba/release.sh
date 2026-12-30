#!/usr/bin/env bash
set -euo pipefail
# Build a game's ROM and copy it to a SuperFW flashcart's SD card, then eject it. A game's own
# release_gba.sh runs this:
#
#   release.sh GBA_FOLDER NAME [options]    # GBA_FOLDER/build/NAME.gba, to the card's top folder
#
# Options:
#   --no-build    copy what was built last
#   --no-eject    leave the card mounted
#   GBA_CARD=/path    (in the environment) the card is mounted elsewhere than /Volumes/SD-FAT32
#
# SuperFW keeps a patch for each ROM by its file's name, /.superfw/patches/NAME.patch, made for the
# build it first saw: on another build it spoils the game. So the old one is deleted, and SuperFW has
# to make it again. Saves and everything else on the card are left alone.
#
# Needs what gba.mk lists. The logo hardware checks comes from devkitPro's gbafix if that is on PATH, or
# else from a ROM already on the card that has it.

die() { echo "ERROR: $*" >&2; exit 1; }

[ $# -ge 2 ] || die "usage: release.sh GBA_FOLDER NAME [--no-build] [--no-eject]"
gba="$1" name="$2"
shift 2
card="${GBA_CARD:-/Volumes/SD-FAT32}"
build=1
eject=1
while [ $# -gt 0 ]; do
    case "$1" in
        --no-build) build=0; shift ;;
        --no-eject) eject=0; shift ;;
        -h|--help) sed -n '9,18p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) die "unknown option '$1' (try --help)" ;;
    esac
done

# The card first, so a build isn't wasted when it isn't in.
[ -d "$card" ] || die "the card isn't mounted at $card. Put it in, or set GBA_CARD to where it is mounted."
[ -w "$card" ] || die "$card isn't writable"

rom="$gba/build/$name.gba"
if [ "$build" = 1 ]; then
    # Arm's toolchain, where it is unpacked in ~/.local/arm and not on PATH.
    if ! command -v arm-none-eabi-g++ > /dev/null; then
        for d in "$HOME"/.local/arm/*/bin; do
            if [ -x "$d/arm-none-eabi-g++" ]; then export PATH="$d:$PATH"; fi
        done
    fi
    command -v arm-none-eabi-g++ > /dev/null || die "arm-none-eabi-g++ isn't on PATH: see lite-godot's gba/gba.mk for what a ROM needs"
    # make doesn't see flags change: the code is all compiled again, for a cart (no CART_TIMING). The maps,
    # sprites and sounds are made only if they are out of date.
    rm -f "$gba"/build/*.o
    make -C "$gba" -j4 CART_TIMING= "build/$name.gba"
fi
[ -f "$rom" ] || die "no $rom: run without --no-build"

# What goes on the card: the ROM, with the logo.
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
python3 -I - "$rom" "$tmp/$name.gba" "$card/$name.gba" "$card"/*.gba <<'E2' || die "nothing copied"
import hashlib, os, sys

LOGO = "08a0153cfd6b0ea54b938f7d209933fa849da0d56f5a34c481060c9ff2fad818" # its SHA-256


def logo(path):
    if not os.path.isfile(path):
        return None
    with open(path, "rb") as f:
        b = f.read(0xA0)[4:]
    return b if hashlib.sha256(b).hexdigest() == LOGO else None


rom, out, *others = sys.argv[1:]
found = next(filter(None, map(logo, [rom, *others])), None)
if not found:
    sys.exit("ERROR: the ROM has no logo, which hardware checks, and no ROM on the card has one to copy: put devkitPro's gbafix on PATH")
with open(rom, "rb") as f:
    data = bytearray(f.read())
data[4:0xA0] = found
with open(out, "wb") as f:
    f.write(data)
E2

# Room on the card, counting the copy already there, which this replaces.
size() { wc -c < "$1" | tr -d ' '; }
need="$(size "$tmp/$name.gba")"
if [ -f "$card/$name.gba" ]; then need=$((need - $(size "$card/$name.gba"))); fi
free=$(($(df -Pk "$card" | awk 'NR == 2 { print $4 }') * 1024))
[ "$need" -le "$free" ] || die "not enough room on the card: $need more bytes needed, $free free"

# The patch goes first: if the copy is cut short, no new ROM is left with the old one.
patch="$card/.superfw/patches/$name.patch"
if [ -f "$patch" ]; then
    rm -f "$patch"
    echo "Deleted the old patch, .superfw/patches/$name.patch"
else
    echo "No old patch for $name"
fi

echo "Copying to $card"
# On macOS, -X leaves out extended attributes, which on a FAT card would become ._ files.
cp_args=()
[ "$(uname -s)" = Darwin ] && cp_args=(-X)
cp ${cp_args[@]+"${cp_args[@]}"} "$tmp/$name.gba" "$card/$name.gba"
sync
cmp "$tmp/$name.gba" "$card/$name.gba" || die "the copy on the card isn't the ROM: run this again"
echo "  $name.gba  $(size "$card/$name.gba") bytes"

if [ "$eject" = 1 ] && command -v diskutil > /dev/null; then
    echo "Ejecting $card"
    diskutil eject "$card" > /dev/null || die "couldn't eject $card: eject it in Finder before taking it out"
    echo "Done: take the card out. SuperFW makes $name's patch again."
else
    echo "Done: eject $card before taking it out. SuperFW makes $name's patch again."
fi

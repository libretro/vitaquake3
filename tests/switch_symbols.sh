#!/bin/sh
# The Switch (libnx) core is a static library: what it leaves undefined, the
# RetroArch it is linked into has to have. RetroArch links libdeko3d only when
# built with HAVE_DEKO3D=1, so the core refers to it weakly (DKR_LIBRARY in
# tr_dk.c), and asks for a deko3d context only where all of it is there.
#   NM=aarch64-none-elf-nm sh tests/switch_symbols.sh vitaquake3_libretro_libnx.a
set -e
core=$1
undefined=$(${NM:-aarch64-none-elf-nm} -u "$core" | sed -n 's/^ *U //p' | sort -u)
[ "$(echo "$undefined" | wc -l)" -gt 20 ] || { echo "switch_symbols: cannot read what $core needs"; exit 1; }
found=$(echo "$undefined" | grep -E '^dk[A-Z]' || true)
if [ -n "$found" ]; then
	echo "switch_symbols: $core needs libdeko3d, which RetroArch does not link by default:" $found
	exit 1
fi
echo "switch_symbols: ok"

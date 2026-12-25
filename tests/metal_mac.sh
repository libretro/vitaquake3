#!/bin/sh
# The Metal renderer on a Mac's own Metal, which is what shows whether Apple
# takes the AIR in code/renderergl1/tr_mtl_air.h: the main menu, a map and a
# cinematic of OpenArena, under Metal's API validation, on a core built with
# make platform=osx. tests/metal.sh holds the renderer to Metal's rules where
# there is no Mac; here nothing is compared, and the frames are kept to look at.
#   sh tests/metal_mac.sh <core.dylib> <out-dir>
# OpenArena's data comes from Ubuntu's packages of it; with none to be had, or
# no Metal device on the machine, nothing is run and that is said.
set -e
core=$1; out=$2
here=$(cd "$(dirname "$0")" && pwd)
pool=http://archive.ubuntu.com/ubuntu/pool/universe/o
mkdir -p "$out/debs" "$out/data"
for deb in openarena-data/openarena-data_0.8.5split-15_all.deb \
	openarena-maps/openarena-081-maps_0.8.5split-14_all.deb \
	openarena-misc/openarena-081-misc_0.8.5split-14_all.deb \
	openarena-players/openarena-081-players_0.8.5split-14_all.deb \
	openarena-players-mature/openarena-081-players-mature_0.8.5split-14_all.deb \
	openarena-textures/openarena-081-textures_0.8.5split-14_all.deb \
	openarena-085-data/openarena-085-data_0.8.5split-15_all.deb \
	openarena-088-data/openarena-088-data_0.8.8-13_all.deb; do
	f=$out/debs/$(basename "$deb")
	[ -f "$f" ] || curl -fsSL -o "$f" "$pool/$deb" || { echo "metal_mac: no $deb to be had; nothing was run"; exit 0; }
	( cd "$out/debs" && ar -x "$(basename "$deb")" && tar -xf data.tar.* -C "$out/data" && rm -f data.tar.* control.tar.* debian-binary )
done
export OA_DATA=$out/data/usr/share/games/openarena/baseoa
sh "$here/oa_qvms.sh" "$out/oa-vm.pk3"
export HEADLESS_METAL=3 HEADLESS_VERBOSE=1
# Metal's own checks of every call, which end the program at the first that is wrong
export MTL_DEBUG_LAYER=1
if ! sh "$here/render_smoke.sh" "$core" "$out/oa-vm.pk3" "$out/draw" > "$out/draw.log" 2>&1; then
	if grep -q 'no Metal device' "$out/draw.log"; then
		echo "metal_mac: no Metal device on this machine; nothing was drawn"
		exit 0
	fi
	grep -a -v 'Detected\|good candidate\|^Scanning\|^Found' "$out/draw.log" | tail -60
	echo "FAIL $(basename "$core"): Metal"
	exit 1
fi
grep -a '^Metal\|^metal:' "$out/draw.log" | sed 's/^/     /'
if grep -a -q 'was made at a draw' "$out/draw.log"; then
	echo "FAIL $(basename "$core"): Metal: pipeline states made in the middle of the game"
	exit 1
fi
echo "ok   $(basename "$core") draws the menu, a map and a cinematic with Metal"

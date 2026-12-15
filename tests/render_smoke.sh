#!/bin/sh
# Runs a core on llvmpipe with OpenArena data: the main menu, then a map.
# Fails on a missing or blank frame and, for a sanitized core, on any report.
#   render_smoke.sh <core.so> <oa-vm.pk3> <out-dir>
set -e
core=$(readlink -f "$1"); vm=$(readlink -f "$2"); out=$3
here=$(cd "$(dirname "$0")" && pwd)
data=/usr/share/games/openarena/baseoa
mkdir -p "$out/menu/baseoa" "$out/map/baseoa"
cc -O2 -Wall -I"$here/../code/libretro-common/include" "$here/retro_headless.c" \
	-o "$out/retro_headless" -ldl -lEGL
for d in menu map; do
	for p in "$data"/*.pk3; do ln -sf "$p" "$out/$d/baseoa/"; done
	# Sorts after pak6-*, whose vm/ entries are Debian's native-module stubs.
	ln -sf "$vm" "$out/$d/baseoa/zzz-vm.pk3"
done
printf 'set bot_enable 0\nwait 5\nmap aggressor\n' > "$out/map/baseoa/autoexec.cfg"

if nm -D "$core" | grep -q __asan_init; then
	export LD_PRELOAD="$(cc -print-file-name=libasan.so):$(cc -print-file-name=libubsan.so)"
	export ASAN_OPTIONS=detect_leaks=1
	export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1:suppressions=$here/ubsan.supp"
fi
"$out/retro_headless" "$core" "$out/menu/baseoa/pak0.pk3" 120 "$out/menu_" 119
"$out/retro_headless" "$core" "$out/map/baseoa/pak0.pk3" 300 "$out/map_" 299
echo "ok   $(basename "$core") renders the menu and a map"

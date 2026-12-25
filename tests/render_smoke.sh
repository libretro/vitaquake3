#!/bin/sh
# Runs a core on llvmpipe with OpenArena data: the main menu, a map, then
# a cinematic (drawn with RE_StretchRaw, as the intro is).
# Fails on a missing or blank frame and, for a sanitized core, on any report.
#   render_smoke.sh <core.so> <oa-vm.pk3> <out-dir>
# SMOKE_MENU_FRAMES and SMOKE_MAP_FRAMES shorten the runs for slow drivers.
# SMOKE_PAK is a pak more, over all others.
# OA_DATA says where OpenArena's paks are, if not where Debian has them.
set -e
menu_frames=${SMOKE_MENU_FRAMES:-120}
map_frames=${SMOKE_MAP_FRAMES:-300}
core=$(readlink -f "$1"); vm=$(readlink -f "$2"); out=$3
here=$(cd "$(dirname "$0")" && pwd)
data=${OA_DATA:-/usr/share/games/openarena/baseoa}
mkdir -p "$out/menu/baseoa" "$out/map/baseoa" "$out/cin/baseoa"
. "$here/harness.sh"
build_harness "$out"
for d in menu map cin; do
	for p in "$data"/*.pk3; do ln -sf "$p" "$out/$d/baseoa/"; done
	# Sorts after pak6-*, whose vm/ entries are Debian's native-module stubs.
	ln -sf "$vm" "$out/$d/baseoa/zzz-vm.pk3"
	if [ -n "$SMOKE_PAK" ]; then ln -sf "$SMOKE_PAK" "$out/$d/baseoa/zzzz-more.pk3"; fi
done
printf 'set bot_enable 0\nwait 5\nmap aggressor\n' > "$out/map/baseoa/autoexec.cfg"
printf 'wait 5\ncinematic idlogo.RoQ\n' > "$out/cin/baseoa/autoexec.cfg"

if nm -D "$core" 2>/dev/null | grep -q __asan_init; then
	export LD_PRELOAD="$(cc -print-file-name=libasan.so):$(cc -print-file-name=libubsan.so)"
	export ASAN_OPTIONS=detect_leaks=1
	export LSAN_OPTIONS="suppressions=$here/lsan_vulkan.supp"
	export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1"
fi
$harness "$core" "$out/menu/baseoa/pak0.pk3" $menu_frames "$out/menu_" $((menu_frames - 1))
$harness "$core" "$out/map/baseoa/pak0.pk3" $map_frames "$out/map_" $((map_frames - 1))
$harness "$core" "$out/cin/baseoa/pak0.pk3" 60 "$out/cin_" 59
echo "ok   $(basename "$core") renders the menu, a map and a cinematic"

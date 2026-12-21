#!/bin/sh
# A core must not end the frontend's process. A fatal error (here: no game
# data) and the quit command must each ask the frontend to close the content
# (RETRO_ENVIRONMENT_SHUTDOWN) and return; before, both called exit(), which
# on Android took RetroArch down with the core.
#   no_exit.sh <core.so> <oa-vm.pk3> <out-dir>
set -e
core=$(readlink -f "$1"); vm=$(readlink -f "$2"); out=$3
here=$(cd "$(dirname "$0")" && pwd)
data=/usr/share/games/openarena/baseoa
mkdir -p "$out/empty/baseoa" "$out/quit/baseoa"
cc -O2 -Wall -I"$here/../code/libretro-common/include" -I"$here/../code/khronos" "$here/retro_headless.c" \
	-o "$out/retro_headless" -ldl -lEGL
: > "$out/empty/baseoa/pak0.pk3"
for p in "$data"/*.pk3; do ln -sf "$p" "$out/quit/baseoa/"; done
ln -sf "$vm" "$out/quit/baseoa/zzz-vm.pk3"
printf 'set bot_enable 0\nwait 5\nmap aggressor\nwait 60\nquit\n' > "$out/quit/baseoa/autoexec.cfg"
if nm -D "$core" 2>/dev/null | grep -q __asan_init; then
	export LD_PRELOAD="$(cc -print-file-name=libasan.so):$(cc -print-file-name=libubsan.so)"
	export ASAN_OPTIONS=detect_leaks=1
	export LSAN_OPTIONS="suppressions=$here/lsan_vulkan.supp"
	export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1"
fi
for d in empty quit; do
	if ! HEADLESS_EXPECT_SHUTDOWN=1 "$out/retro_headless" "$core" "$out/$d/baseoa/pak0.pk3" 200 "$out/${d}_" > "$out/$d.log" 2>&1; then
		echo "FAIL $(basename "$core"): $d did not hand control back"; tail -5 "$out/$d.log"; exit 1
	fi
done
echo "ok   $(basename "$core") asks the frontend to close on a fatal error and on quit"

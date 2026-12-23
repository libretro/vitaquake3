#!/bin/sh
# Plays the same OpenArena bot match twice and requires identical frames:
# the same inputs must replay the same game.
#   determinism.sh <core.so> <oa-vm.pk3> <out-dir>
set -e
core=$(readlink -f "$1"); vm=$(readlink -f "$2"); out=$3
here=$(cd "$(dirname "$0")" && pwd)
data=/usr/share/games/openarena/baseoa
frames=${DETERMINISM_FRAMES:-900}
mkdir -p "$out/bots/baseoa"
. "$here/harness.sh"
build_harness "$out"
# frame against frame: a small picture tells as much, and draws much faster
export HEADLESS_OPTIONS="${HEADLESS_OPTIONS:-vitaquakeiii_resolution=480x272}"
for p in "$data"/*.pk3; do ln -sf "$p" "$out/bots/baseoa/"; done
ln -sf "$vm" "$out/bots/baseoa/zzz-vm.pk3"
printf 'set bot_enable 1\nset g_spSkill 4\nwait 5\nmap aggressor\nwait 60\naddbot Angelyss 4\naddbot Dark 4\naddbot Rai 4\naddbot Tanisha 4\n' \
	> "$out/bots/baseoa/autoexec.cfg"

if nm -D "$core" 2>/dev/null | grep -q __asan_init; then
	export LD_PRELOAD="$(cc -print-file-name=libasan.so):$(cc -print-file-name=libubsan.so)"
	export ASAN_OPTIONS=detect_leaks=1
	export LSAN_OPTIONS="suppressions=$here/lsan_vulkan.supp"
	export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1"
fi
for run in a b; do
	$harness "$core" "$out/bots/baseoa/pak0.pk3" $frames "$out/bots_${run}_" \
		$((frames / 2)) $((frames - 1)) > "$out/bots_$run.log" 2>&1
	# Different wall-clock seconds, so a time-based seed cannot pass.
	[ $run = b ] || sleep 2
done
for f in $((frames / 2)) $((frames - 1)); do
	if ! cmp -s "$out/bots_a_$f.ppm" "$out/bots_b_$f.ppm"; then
		echo "FAIL frame $f differs between two runs of the same bot match"
		exit 1
	fi
done
echo "ok   $(basename "$core") replays a bot match identically"

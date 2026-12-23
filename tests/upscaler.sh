#!/bin/sh
# A frontend's temporal upscaler on the Vulkan renderer (a .so core) or the
# Direct3D 12 one (a .dll core, run under Wine): the harness asks
# for frames of 640x362 (the core's 960x544 as the output) and checks each
# frame's inputs; then, in a match, the frame before warped by a frame's
# motion vectors must look like the frame much more than the frame before
# as it is does, with the camera turning and walking, strafing (depth's
# parallax), and looking up (the gun in hand moves with the camera).
# Needs a Vulkan driver: lavapipe's, from /opt/lavapipe, when none is set.
# Under Wine (vkd3d) a .dll core is built with D3D12_TEST_DXBC=1.
#   upscaler.sh <core.so> <oa-vm.pk3> <out-dir>
set -e
core=$(readlink -f "$1"); vm=$(readlink -f "$2"); out=$3
here=$(cd "$(dirname "$0")" && pwd)
data=/usr/share/games/openarena/baseoa
mkdir -p "$out/game/baseoa"
. "$here/harness.sh"
build_harness "$out"
cc -O2 -Wall "$here/mv_check.c" -o "$out/mv_check" -lm
for p in "$data"/*.pk3; do ln -sf "$p" "$out/game/baseoa/"; done
ln -sf "$vm" "$out/game/baseoa/zzz-vm.pk3"
printf 'set bot_enable 0\nwait 5\ndevmap aggressor\n' > "$out/game/baseoa/autoexec.cfg"
case "$core" in
*.dll) api=HEADLESS_D3D12 ;;
*)     api=HEADLESS_VULKAN ;;
esac
if [ -z "$VK_ICD_FILENAMES" ] && [ -f /opt/lavapipe/lvp_icd.json ]; then
	export VK_ICD_FILENAMES=/opt/lavapipe/lvp_icd.json
fi

if nm -D "$core" 2>/dev/null | grep -q __asan_init; then
	asan="$(cc -print-file-name=libasan.so):$(cc -print-file-name=libubsan.so)"
	export ASAN_OPTIONS=detect_leaks=1
	export LSAN_OPTIONS="suppressions=$here/lsan_vulkan.supp"
	export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1"
fi

# check <name> <pad script> <frame>: frames <frame - 1> and <frame>
check() {
	rm -f "$out/game/baseoa/q3config.cfg"
	env $api=2 HEADLESS_UPSCALER=640x362 HEADLESS_PAD="$2" LD_PRELOAD="$asan" $harness "$core" \
		"$out/game/baseoa/pak0.pk3" $(($3 + 20)) "$out/$1_" $(($3 - 1)) $3 > "$out/$1.log" 2>&1 \
		|| { tail -20 "$out/$1.log"; echo "FAIL $1: the run with an upscaler"; exit 1; }
	"$out/mv_check" "$out/$1_$(($3 - 1)).ppm" "$out/$1_$3.ppm" "$out/$1_$3.mv" 0.75 \
		|| { echo "FAIL $1: the motion vectors"; exit 1; }
}
check turn "400:rright/60+lup/50" 561
check strafe "400:lright" 451
check look "400:rup/40" 431
# Run-ahead's unseen frames leave no trace: the frame and its vectors are a
# plain run's, so the upscaler's history goes on.
export HEADLESS_RUNAHEAD=300:560
check turn_ahead "400:rright/60+lup/50" 561
unset HEADLESS_RUNAHEAD
for f in 561.ppm 561.mv; do
	cmp "$out/turn_$f" "$out/turn_ahead_$f" || { echo "FAIL run-ahead changes what the upscaler gets"; exit 1; }
done
echo "ok   $(basename "$core") hands a temporal upscaler frames whose motion vectors hold"

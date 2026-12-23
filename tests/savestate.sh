#!/bin/sh
# Savestates on an OpenArena bot match: save, play on, load, and the replay
# must show the same frames; the state saved right after the load must match
# the one loaded; a state from another session or from before a map change
# must be turned down. Then the same in the main menu, and run-ahead's
# save-run-load on every frame must end where a plain run does.
#   savestate.sh <core.so> <oa-vm.pk3> <out-dir>
set -e
core=$(readlink -f "$1"); vm=$(readlink -f "$2"); out=$3
here=$(cd "$(dirname "$0")" && pwd)
data=/usr/share/games/openarena/baseoa
frames=${SAVESTATE_FRAMES:-700}
mkdir -p "$out/ss_bots/baseoa" "$out/ss_menu/baseoa"
. "$here/harness.sh"
build_harness "$out"
# frame against frame: a small picture tells as much, and draws much faster
export HEADLESS_OPTIONS="${HEADLESS_OPTIONS:-vitaquakeiii_resolution=480x272}"
for d in ss_bots ss_menu; do
	for p in "$data"/*.pk3; do ln -sf "$p" "$out/$d/baseoa/"; done
	ln -sf "$vm" "$out/$d/baseoa/zzz-vm.pk3"
done
printf 'set bot_enable 1\nset g_spSkill 4\nwait 5\nmap aggressor\nwait 60\naddbot Angelyss 4\naddbot Dark 4\naddbot Rai 4\naddbot Tanisha 4\n' \
	> "$out/ss_bots/baseoa/autoexec.cfg"

if nm -D "$core" 2>/dev/null | grep -q __asan_init; then
	export LD_PRELOAD="$(cc -print-file-name=libasan.so):$(cc -print-file-name=libubsan.so)"
	export ASAN_OPTIONS=detect_leaks=1
	export LSAN_OPTIONS="suppressions=$here/lsan_vulkan.supp"
	export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1"
fi

# The bots fight from about frame 150 on; replay a stretch of it.
from=$((frames * 4 / 7)); to=$((frames - 1))
HEADLESS_SAVESTATE=$from:$to $harness "$core" \
	"$out/ss_bots/baseoa/pak0.pk3" $frames "$out/ss_bots_" > "$out/ss_bots.log" 2>&1 \
	|| { cat "$out/ss_bots.log"; echo "FAIL bot match savestate replay"; exit 1; }
grep savestate: "$out/ss_bots.log"

# Saved in the menu, before the autoexec's map change: must not load in game.
HEADLESS_SAVESTATE=3:199 HEADLESS_SAVESTATE_STALE=1 $harness "$core" \
	"$out/ss_bots/baseoa/pak0.pk3" 200 "$out/ss_stale_" > "$out/ss_stale.log" 2>&1 \
	|| { cat "$out/ss_stale.log"; echo "FAIL a state from before a map change"; exit 1; }
grep savestate: "$out/ss_stale.log"

HEADLESS_SAVESTATE=60:119 $harness "$core" \
	"$out/ss_menu/baseoa/pak0.pk3" 120 "$out/ss_menu_" > "$out/ss_menu.log" 2>&1 \
	|| { cat "$out/ss_menu.log"; echo "FAIL menu savestate replay"; exit 1; }
grep savestate: "$out/ss_menu.log"
# Run-ahead: every frame of the fight saved, run unseen, loaded and rerun.
ra=$((frames * 5 / 7))
$harness "$core" "$out/ss_bots/baseoa/pak0.pk3" $ra "$out/ra_plain_" \
	> "$out/ra_plain.log" 2>&1 || { cat "$out/ra_plain.log"; echo "FAIL plain run"; exit 1; }
HEADLESS_RUNAHEAD=$((ra * 3 / 5)):$((ra - 1)) $harness "$core" \
	"$out/ss_bots/baseoa/pak0.pk3" $ra "$out/ra_ahead_" > "$out/ra_ahead.log" 2>&1 \
	|| { cat "$out/ra_ahead.log"; echo "FAIL run-ahead run"; exit 1; }
grep runahead: "$out/ra_ahead.log"
if ! cmp -s "$out/ra_plain_$((ra - 1)).ppm" "$out/ra_ahead_$((ra - 1)).ppm"; then
	echo "FAIL run-ahead ends on a different frame than a plain run"
	exit 1
fi
# The same with the player moving and turning on part-pushed sticks: the
# movement axes and the look remainder must come back with the state.
pad="150:lup/40+rright/30 $((ra * 3 / 5 + 7)):lleft/60+rup/20 $((ra - 20)):-"
HEADLESS_PAD=$pad $harness "$core" "$out/ss_bots/baseoa/pak0.pk3" $ra "$out/rap_plain_" \
	> "$out/rap_plain.log" 2>&1 || { cat "$out/rap_plain.log"; echo "FAIL plain run with sticks"; exit 1; }
HEADLESS_PAD=$pad HEADLESS_RUNAHEAD=$((ra * 3 / 5)):$((ra - 1)) $harness "$core" \
	"$out/ss_bots/baseoa/pak0.pk3" $ra "$out/rap_ahead_" > "$out/rap_ahead.log" 2>&1 \
	|| { cat "$out/rap_ahead.log"; echo "FAIL run-ahead run with sticks"; exit 1; }
if ! cmp -s "$out/rap_plain_$((ra - 1)).ppm" "$out/rap_ahead_$((ra - 1)).ppm"; then
	echo "FAIL run-ahead with the sticks ends on a different frame than a plain run"
	exit 1
fi
# Run-ahead from the menu into the map: the frames run ahead never load it, so
# every state still loads, and the match is the one a plain run gets.
HEADLESS_RUNAHEAD=3:$((ra - 1)) $harness "$core" "$out/ss_bots/baseoa/pak0.pk3" $ra \
	"$out/ra_map_" > "$out/ra_map.log" 2>&1 \
	|| { cat "$out/ra_map.log"; echo "FAIL run-ahead across a map change"; exit 1; }
if ! cmp -s "$out/ra_plain_$((ra - 1)).ppm" "$out/ra_map_$((ra - 1)).ppm"; then
	echo "FAIL run-ahead across a map change ends on a different frame than a plain run"
	exit 1
fi
echo "ok   $(basename "$core") savestates replay identically"

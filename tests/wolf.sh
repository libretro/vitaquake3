#!/bin/sh
# Return to Castle Wolfenstein: a level is started and played with a gamepad;
# saved and loaded; slots go on in another run, from the briefing, a cutscene and
# the mission; and a savestate, run-ahead and a second run all end in the
# same picture. Needs the game's paks: id Software's free single-player demo
# will do.
#   wolf.sh <core.so> <folder with pak0.pk3> <out-dir>
set -e
core=$(readlink -f "$1"); data=$(readlink -f "$2"); out=$3
here=$(cd "$(dirname "$0")" && pwd)
. "$here/harness.sh"
mkdir -p "$out"
build_harness "$out"
export HEADLESS_OPTIONS=vitaquakeiii_resolution=480x272
export HEADLESS_DEVICE=modern
if nm -D "$core" 2>/dev/null | grep -q __asan_init; then
	sanitize="LD_PRELOAD=$(cc -print-file-name=libasan.so):$(cc -print-file-name=libubsan.so)"
	export ASAN_OPTIONS=detect_leaks=1
	export LSAN_OPTIONS="suppressions=$here/lsan_vulkan.supp"
	export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1"
fi
start='wait 5\nspdevmap escape1\n'
# A leaves the briefing, and the first scene; then forward, sprinting, a shot,
# and turning about
pad="150:a 155:- 260:a 265:- 400:lup 460:lup+l3 500:- 510:r2 530:- 560:rright+lup 640:- 700:lup+rright/30 800:-"

# run <name> <autoexec> <frames> <pictures> [VAR=value ...]
run() {
	name=$1; cfg=$2; n=$3; shots=$4; shift 4
	rm -rf "$out/$name"
	mkdir -p "$out/$name/main"
	for p in "$data"/*.pk3; do ln -s "$p" "$out/$name/main/"; done
	printf "$cfg" > "$out/$name/main/autoexec.cfg"
	env ${sanitize:+"$sanitize"} HEADLESS_VERBOSE=1 HEADLESS_PAD="$pad" "$@" $harness "$core" \
		"$out/$name/main/pak0.pk3" "$n" "$out/${name}_" $shots \
		> "$out/$name.log" 2>&1 || { tail -40 "$out/$name.log"; echo "FAIL $name"; exit 1; }
}

run plain "$start" 900 "480 899"
grep -q "VM_Create\|ERROR" "$out/plain.log" && { grep "VM_Create\|ERROR" "$out/plain.log"; exit 1; }
[ -s "$out/plain/main/save/autosave/escape1.svg" ] || { echo "FAIL plain: no autosave"; exit 1; }
cmp -s "$out/plain_480.ppm" "$out/plain_899.ppm" && { echo "FAIL plain: nothing moves"; exit 1; }
run again "$start" 900 899
run runahead "$start" 900 899 HEADLESS_RUNAHEAD=450:898
run state "$start" 900 899 HEADLESS_SAVESTATE=500:899
for t in again runahead state; do
	cmp "$out/plain_899.ppm" "$out/${t}_899.ppm" || { echo "FAIL $t: ends in another picture"; exit 1; }
done
# slots, as files: in the briefing, in the cutscene, and in the mission
run slots "$start" 860 "125 700 855" \
	HEADLESS_STATES="save:120:$out/slot1.state save:850:$out/slot3.state"
near() { python3 "$here/pic_near.py" "$out/$1.ppm" "$out/$2.ppm" > "$out/near.log" \
	|| { cat "$out/near.log"; echo "FAIL $2 is not where $1 was"; exit 1; }; }
pad="150:a 155:-"
run scene "$start" 500 "240 440" HEADLESS_STATES="save:220:$out/slot2.state"
pad=
run briefing 'wait 5\n' 120 "59 90" HEADLESS_STATES="load:60:$out/slot1.state"
near slots_125 briefing_90
run cutscene 'wait 5\n' 300 280 HEADLESS_STATES="load:60:$out/slot2.state"
near scene_440 cutscene_280
run mission 'wait 5\n' 120 90 HEADLESS_STATES="load:60:$out/slot3.state"
near slots_855 mission_90
cmp "$out/slots/main/save/current.svg" "$out/mission/main/save/current.svg" \
	|| { echo "FAIL mission: another saved game to start again from"; exit 1; }
rm -f "$out"/slot?.state
# a mission that is left for the menu, and the next
run left "${start}wait 100\ndisconnect\nwait 20\nspdevmap crypt1\n" 400 399
pad="150:a 155:- 260:a 265:- 400:lup 460:-"
run saved "${start}wait 980\nsavegame test\nwait 400\nloadgame test\n" 1100 "480 1099"
[ -s "$out/saved/main/save/test.svg" ] || { echo "FAIL saved: no savegame"; exit 1; }
[ "$(grep -c "vm file vm/qagame" "$out/saved.log")" = 2 ] || { echo "FAIL saved: not loaded"; exit 1; }
# in a folder of another name it is known by its pak
pad=
run named 'wait 5\n' 60 59
rm -rf "$out/other"
mkdir -p "$out/other/rtcw"
for p in "$data"/pak0.pk3; do ln -sf "$p" "$out/other/rtcw/"; done
printf 'wait 5\n' > "$out/other/rtcw/autoexec.cfg"
env ${sanitize:+"$sanitize"} HEADLESS_VERBOSE=1 $harness "$core" "$out/other/rtcw/pak0.pk3" 60 \
	"$out/other_" 59 > "$out/other.log" 2>&1 || { tail -40 "$out/other.log"; echo "FAIL other"; exit 1; }
cmp "$out/named_59.ppm" "$out/other_59.ppm" || { echo "FAIL other: not this game's menu"; exit 1; }
echo "ok   $(basename "$core") runs Return to Castle Wolfenstein"

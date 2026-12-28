#!/bin/sh
# Gamepad menu navigation on OpenArena's menus: the D-pad and the left stick
# move the highlight, A selects, B goes back, with no pointer to steer. Each
# case plays a pad script (HEADLESS_PAD) that ends on the menu's way out of
# the game, so the core asking the frontend to close is the proof that every
# step landed on the item it meant to; one step off and it does not quit.
#   menu_nav.sh <core.so> <oa-vm.pk3> <out-dir>
set -e
core=$(readlink -f "$1"); vm=$(readlink -f "$2"); out=$3
here=$(cd "$(dirname "$0")" && pwd)
data=/usr/share/games/openarena/baseoa
mkdir -p "$out/menu/baseoa" "$out/game/baseoa"
. "$here/harness.sh"
build_harness "$out"
for d in menu game; do
	for p in "$data"/*.pk3; do ln -sf "$p" "$out/$d/baseoa/"; done
	ln -sf "$vm" "$out/$d/baseoa/zzz-vm.pk3"
done
printf 'set bot_enable 0\nwait 5\nmap aggressor\n' > "$out/game/baseoa/autoexec.cfg"

if nm -D "$core" 2>/dev/null | grep -q __asan_init; then
	export LD_PRELOAD="$(cc -print-file-name=libasan.so):$(cc -print-file-name=libubsan.so)"
	export ASAN_OPTIONS=detect_leaks=1
	export LSAN_OPTIONS="suppressions=$here/lsan_vulkan.supp"
	export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1"
fi

# run <name> <dir> <frames> <want: quit|stay> <pad script>
run() {
	rm -f "$out/$2/baseoa/q3config.cfg"
	HEADLESS_PAD="$5" HEADLESS_EXPECT_SHUTDOWN=1 $harness "$core" \
		"$out/$2/baseoa/pak0.pk3" $3 "$out/$1_" > "$out/$1.log" 2>&1 || true
	if grep -q "shutdown requested" "$out/$1.log"; then got=quit; else got=stay; fi
	if [ $got != $4 ]; then
		tail -5 "$out/$1.log"
		echo "FAIL $1: wanted $4, the menus gave $got"
		exit 1
	fi
}

# The main menu is up from frame 60: SINGLE PLAYER, MULTIPLAYER, SETUP,
# DEMOS, STATISTICS, MODS, EXIT, wrapping. Down twice to SETUP, A opens it,
# B comes back, up three times wraps to EXIT, A quits. Before, B was an
# in-game key and opened PLAYER SETTINGS instead.
dpad="80:down 84:- 88:down 92:- 100:a 104:- 130:b 134:- 150:up 154:- 158:up 162:- 166:up 170:- 180:a 184:-"
run dpad menu 260 quit "$dpad"
# The same with the left stick, read as a bitmask pad this time.
stick="80:ldown 84:- 88:ldown 92:- 100:a 104:- 130:b 134:- 150:lup 154:- 158:lup 162:- 166:lup 170:- 180:a 184:-"
HEADLESS_PAD_BITMASKS=1 run stick menu 260 quit "$stick"
# Held down from frame 80: one step, then after 2/5 s (24 frames at the
# harness's 60) one every 6 frames - steps at 80, 104, 110, 116, 122, 128
# reach EXIT; released before a seventh.
run repeat menu 220 quit "80:down 131:- 140:a 144:-"
# The right stick parks the pointer on DEMOS; D-pad steps must not be
# pulled back under it (a still pointer used to re-take the highlight every
# frame). Down three times to EXIT.
run hover menu 220 quit "70:rright+rdown 79:rright 82:- 100:down 104:- 108:down 112:- 116:down 120:- 130:a 134:-"
# In a match: Start opens the in-game menu, the stick wraps up to EXIT
# GAME, A asks, left moves from NO to YES, A quits.
run ingame game 400 quit "250:start 254:- 270:lup 274:- 290:a 294:- 310:lleft 314:- 330:a 334:-"
# The on-screen keyboard: SETUP, PLAYER, down to the name field, Y opens
# the keyboard, R2 to the field's end, X thirteen times clears
# "UnnamedPlayer", then L (shift) left to P, down right to a, right right
# to d, Start (Enter), B closes the keyboard and B leaves the menu, which
# saves the name. The config the run writes must hold it.
osk="80:down 84:- 88:down 92:- 100:a 104:- 130:a 134:- 200:down 203:- 208:y 211:- 216:r2 219:-"
t=224; i=0
while [ $i -lt 13 ]; do osk="$osk $t:x $((t + 3)):-"; t=$((t + 8)); i=$((i + 1)); done
for k in l left a down right a right right a start b b; do
	osk="$osk $t:$k $((t + 3)):-"; t=$((t + 8))
done
run osk menu $((t + 60)) stay "$osk"
if ! grep -q 'seta name "Pad"' "$out/menu/baseoa/q3config.cfg"; then
	grep 'seta name' "$out/menu/baseoa/q3config.cfg"
	echo "FAIL osk: the name typed on the on-screen keyboard was not kept"
	exit 1
fi
# Started again on that config, the game keeps the name: the frontend's
# user name is for a player who has not chosen one.
$harness "$core" "$out/menu/baseoa/pak0.pk3" 100 "$out/keep_" > "$out/keep.log" 2>&1 || true
if ! grep -q 'seta name "Pad"' "$out/menu/baseoa/q3config.cfg"; then
	grep 'seta name' "$out/menu/baseoa/q3config.cfg"
	echo "FAIL keep: the next start put the default name back"
	exit 1
fi
# Option off: the pad's in-game keys reach the menus as before, so B
# selects instead of going back and the D-pad script does not quit.
HEADLESS_OPTIONS=vitaquakeiii_menu_nav=disabled run optoff menu 260 stay "$dpad"

# The core's own menus (its embedded q3_ui, used for baseq3; OpenArena's
# art stands in for Quake III's) go by where things are on the screen. The
# single player level menu opens on FIGHT, under the four level pictures;
# each walk picks a picture with the arrows, goes back to FIGHT and starts
# it, so the level that starts shows that every step went where it looks
# it should. Before, up and down went by the menu's list and left and
# right did nothing there.
mkdir -p "$out/q3/baseq3"
for p in "$data"/*.pk3; do ln -sf "$p" "$out/q3/baseq3/"; done
ln -sf "$vm" "$out/q3/baseq3/zzz-vm.pk3"
# level <name> <map it must start> <keys...>: from the main menu, past the
# film that is shown first
level() {
	name=$1; want=$2; shift 2
	pad="40:a 44:- 80:a 84:-"; t=160
	for key in "$@"; do pad="$pad $t:$key $((t + 4)):-"; t=$((t + 16)); done
	pad="$pad $((t + 60)):a $((t + 64)):-"
	rm -f "$out/q3/baseq3/q3config.cfg"
	HEADLESS_VERBOSE=1 HEADLESS_PAD="$pad" $harness "$core" \
		"$out/q3/baseq3/pak0.pk3" $((t + 400)) "$out/${name}_" > "$out/$name.log" 2>&1 \
		|| { tail -5 "$out/$name.log"; echo "FAIL $name: the run failed"; exit 1; }
	if ! grep -q "Server: $want\$" "$out/$name.log"; then
		grep "Server: " "$out/$name.log" | tail -1
		echo "FAIL $name: wanted $want"
		exit 1
	fi
}
# FIGHT, left to SKIRMISH, up to the third picture, left to the second,
# pick it, down to RESET under it, right twice to FIGHT.
level grid_left oa_minia left up left a down right right a
# Up to the third picture, right to the fourth, pick it, down to FIGHT.
level grid_right slimefac left up right a down a

# The pad's held keys and repeat counts are game state: a savestate taken
# mid-repeat must replay the same frames, and run-ahead (save, run unseen,
# load, run) must end where a plain run does.
walk="80:down 131:- 150:lup 175:- 185:a 189:-"
rm -f "$out/menu/baseoa/q3config.cfg"
HEADLESS_PAD="$walk" HEADLESS_SAVESTATE=100:210 $harness "$core" \
	"$out/menu/baseoa/pak0.pk3" 220 "$out/ss_" > "$out/ss.log" 2>&1 \
	|| { tail -5 "$out/ss.log"; echo "FAIL savestate replay under pad input"; exit 1; }
grep "savestate: replayed" "$out/ss.log"
for m in plain ahead; do
	rm -f "$out/menu/baseoa/q3config.cfg"
	if [ $m = ahead ]; then ra="env HEADLESS_RUNAHEAD=70:219"; else ra=; fi
	HEADLESS_PAD="$walk" $ra $harness "$core" \
		"$out/menu/baseoa/pak0.pk3" 220 "$out/ra_${m}_" > "$out/ra_$m.log" 2>&1 \
		|| { tail -5 "$out/ra_$m.log"; echo "FAIL $m run under pad input"; exit 1; }
done
grep "runahead:" "$out/ra_ahead.log"
if ! cmp -s "$out/ra_plain_219.ppm" "$out/ra_ahead_219.ppm"; then
	echo "FAIL run-ahead under pad input ends on a different frame than a plain run"
	exit 1
fi
echo "ok   $(basename "$core") menus follow the D-pad and the stick"

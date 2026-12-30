#!/bin/sh
# A match of Link Play, one over a frontend's link bus (code/libretro/net_link.c):
# consoles on RetroArch's own bus and scheduler, each with its own gamepad and
# game folder, from the core's main menu into one match. What the server logs
# says who came, who went and which match it was. Then the same match with the
# consoles run in the other order, and saved, played on and loaded, must show
# the same pictures.
#   link.sh <core.so> <oa-vm.pk3> <out-dir> [RetroArch's source folder]
# Without the last, RetroArch's libretro-common is fetched. OA_UI, if set, is the
# ui.qvm of OpenArena 0.8.8 (embedded_ui_qvm_build.sh keeps one,
# ui_oa_stock.qvm): the match is then played from OpenArena's menus too.
set -e
core=$(readlink -f "$1"); vm=$(readlink -f "$2"); out=$3
here=$(cd "$(dirname "$0")" && pwd)
data=/usr/share/games/openarena/baseoa
rev=876c468
mkdir -p "$out"
if [ -n "$4" ]; then
	common=$4/libretro-common
else
	common=$out/retroarch/libretro-common
	if [ ! -d "$common" ]; then
		git clone -q --filter=blob:none --no-checkout https://github.com/libretro/RetroArch.git "$out/retroarch"
		git -C "$out/retroarch" checkout -q $rev -- libretro-common
	fi
fi
cc -O2 -Wall -I"$here/../code/libretro-common/include" -I"$common/include" -I"$here/../code/khronos" \
	"$here/retro_link.c" "$common/link/link_bus.c" "$common/link/link_sched.c" "$common/libco/libco.c" \
	"$common/memmap/memmap.c" -o "$out/retro_link" -ldl -lEGL -lGL -lpthread

# OpenArena's art stands in for Quake III's, with the core's own menus
n=0
for name in Alfa Bravo Carol; do
	mkdir -p "$out/c$n/baseq3"
	for p in "$data"/*.pk3; do ln -sf "$p" "$out/c$n/baseq3/"; done
	ln -sf "$vm" "$out/c$n/baseq3/zzz-vm.pk3"
	printf 'set name %s\nset s_musicvolume 0\n' $name > "$out/c$n/baseq3/autoexec.cfg"
	n=$((n + 1))
done

fail() { echo "FAIL $1"; exit 1; }
game=baseq3
# link <name> <consoles> <frames>
link() {
	set -- "$1" "$2" "$3" 0 ""
	while [ $4 -lt $2 ]; do
		rm -f "$out/c$4/$game/q3config.cfg"
		set -- "$1" "$2" "$3" $(($4 + 1)) "$5 $out/c$4/$game/pak0.pk3"
	done
	"$out/retro_link" "$core" "$out/$1." $3 $5 > "$out/$1.log" 2>&1 \
		|| { grep -v "andidate\|^Detected\|^Scanning\|^Found" "$out/$1.log" | tail -8; fail "$1"; }
}
# said <name> <console> <text>: it is in that console's log
said() { grep -q "$3" "$out/$1.$2.log" || { tail -5 "$out/$1.$2.log"; fail "$1: console $2 never said \"$3\""; }; }
not_said() { ! grep "$3" "$out/$1.$2.log" || fail "$1: console $2 said that"; }

small=vitaquakeiii_resolution=480x272
export LINK_OPTIONS0=$small LINK_OPTIONS1=$small LINK_OPTIONS2=$small
# X skips the opening film, if there is one. Down twice to LINK PLAY, A: the menu opens on FIGHT
in0="40:x 44:- 80:down 84:- 88:down 92:- 100:a 104:-"
in1="40:x 44:- 100:down 104:- 108:down 112:- 120:a 124:-"
move0="330:lup 370:lup+rright/40 400:lup+r2 440:rleft/60+lup 470:-"
move1="340:lup+rleft/40 380:lup+r2 420:lup+a 450:rright/70+r2 480:-"

# One starts the match, the other is taken along; nothing of it may depend on
# which console the frontend runs first.
export LINK_PAD0="$in0 200:a 204:- $move0" LINK_PAD1="$in1 $move1"
LINK_HASHES=$out/match.txt link match 2 500
said match 0 "Bravo.* entered the game"
not_said match 0 "Unpure\|timed out\|left the link"
LINK_HASHES=$out/order.txt LINK_PICK=reversed link order 2 500
cmp "$out/match.txt" "$out/order.txt" || fail "the order of the consoles shows"
echo "ok   a match from the menus"

# The whole session saved, played on, loaded and played again: in the menus,
# and in the match. (A state from before a
# map change is turned down, linked or not: savestate.sh.)
LINK_SAVESTATE=130:190 link replay_menu 2 191
grep "savestate: frames" "$out/replay_menu.log"
LINK_SAVESTATE=380:490 link replay_play 2 491
grep "savestate: frames" "$out/replay_play.log"

# The session in files, and in it again after a restart of the frontend: from
# the menus, both are back in the match, where they were. One that goes at that
# moment is not waited for forever. And in one run, from a match that has ended
# since, then back to the menus.
LINK_STATES="save:490:$out/session" LINK_SHOTS=489 link slot_saved 2 500
LINK_STATES="load:60:$out/session" LINK_SHOTS=75 LINK_PAD0= LINK_PAD1= link slot_loaded 2 120
python3 "$here/pic_near.py" "$out/slot_saved.489.ppm" "$out/slot_loaded.75.ppm" || fail "slot: the match is another"
not_said slot_loaded 0 "Unpure\|timed out\|left the link\|connected$"
LINK_STATES="load:60:$out/session" LINK_GONE=1:61 LINK_PAD0= LINK_PAD1= link slot_gone 2 200
LINK_RESTART=0:500 LINK_STATES="save:490:$out/session save:530:$out/session2 load:560:$out/session load:600:$out/session2" \
	LINK_SHOTS="489 529 575 640" link slot_again 2 650
python3 "$here/pic_near.py" "$out/slot_again.489.ppm" "$out/slot_again.575.ppm" || fail "slot: the match is another"
rm -f "$out"/session*
echo "ok   a session loaded by the next one"

# Both press FIGHT in the same frame: the first console's match goes ahead
LINK_PAD1="$in1 200:a 204:-" link both 2 500
said both 0 "Bravo.* entered the game"
echo "ok   two matches started at once become one"

# One leaves and comes back through the menu; then the one who runs the match
# leaves, which ends it, and the other starts the next
LINK_PAD0="$in0 200:a 204:- 640:start 644:- 656:up 660:- 672:up 676:- 688:a 692:- 760:down 764:- 768:down 772:- 780:a 784:-" \
LINK_PAD1="$in1 340:start 344:- 356:up 360:- 372:up 376:- 388:a 392:- 440:down 444:- 448:down 452:- 460:a 464:-
	760:b 764:- 780:down 784:- 788:down 792:- 800:a 804:- 850:a 854:-" link again 2 1000
said again 0 "Bravo.* disconnected"
[ $(grep -c "Bravo.* entered the game" "$out/again.0.log") = 2 ] || fail "again: Bravo did not come back"
said again 1 "Alfa.* entered the game"
echo "ok   leaving and coming back"

# A console that is gone is let go of, and the match goes on
LINK_GONE=1:350 link gone 2 700
said gone 0 "Bravo.* left the link"
LINK_GONE=0:350 link gone_host 2 700
said gone_host 1 "not on the link any more"
echo "ok   either console can go"

# The frontend's Restart leaves the match for the main menu as the menu's own
# way out does: one restarts and comes back, then the one who runs the match
# does, which ends it for the other
LINK_RESTART=1:350 LINK_PAD1="$in1 440:down 444:- 448:down 452:- 460:a 464:-" link restart 2 700
said restart 0 "Bravo.* disconnected"
not_said restart 0 "timed out\|left the link"
[ $(grep -c "Bravo.* entered the game" "$out/restart.0.log") = 2 ] || fail "restart: Bravo did not come back"
LINK_RESTART=0:350 LINK_PAD0="$in0 200:a 204:- 440:down 444:- 448:down 452:- 460:a 464:- 540:a 544:-" link restart_host 2 900
said restart_host 1 "The host has left"
echo "ok   either console restarts"

# Consoles that run at different rates
LINK_OPTIONS1="$small vitaquakeiii_framerate=144" link rates 2 500
said rates 0 "Bravo.* entered the game"
not_said rates 0 "timed out\|left the link"
echo "ok   60 and 144 frames per second"

# Three of them
LINK_PAD2=$in1 link three 3 500
said three 0 "Bravo.* entered the game"
said three 0 "Carol.* entered the game"
echo "ok   three consoles"

# OpenArena: 0.8.8's menus are the core's own with the item in them, any
# others are left as they are
if [ -n "$OA_UI" ]; then
	game=baseoa
	for n in 0 1; do
		mkdir -p "$out/c$n/baseoa"
		for p in "$data"/*.pk3; do ln -sf "$p" "$out/c$n/baseoa/"; done
		ln -sf "$vm" "$out/c$n/baseoa/zzz-vm.pk3"
		rm -f "$out/c$n/baseoa/zzzz-ui.pk3"
		cp "$out/c$n/baseq3/autoexec.cfg" "$out/c$n/baseoa/"
	done
	link oa_other 2 300
	said oa_other 0 "vm/ui.qvm"
	not_said oa_other 0 "vm/ui.qvm (embedded)"
	for n in 0 1; do
		python3 -c "import sys, zipfile
zipfile.ZipFile(sys.argv[1], 'w', zipfile.ZIP_DEFLATED).write(sys.argv[2], 'vm/ui.qvm')" "$out/c$n/baseoa/zzzz-ui.pk3" "$OA_UI"
	done
	link oa 2 500
	said oa 0 "vm/ui.qvm (embedded)"
	said oa 0 "Bravo.* entered the game"
	echo "ok   OpenArena"
fi

echo "ok   $(basename "$core") plays over a link"

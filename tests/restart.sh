#!/bin/sh
# The frontend's Restart (retro_reset): from a bot match, a match being
# recorded, a demo, a video, the console and a submenu, with commands still
# waiting, twice in a row and under run-ahead, it must end in the main menu,
# and that menu must start a match again. And another game loaded after one.
#   restart.sh <core.so> <oa-vm.pk3> <out-dir>
set -e
core=$(readlink -f "$1"); vm=$(readlink -f "$2"); out=$3
here=$(cd "$(dirname "$0")" && pwd)
data=/usr/share/games/openarena/baseoa
. "$here/harness.sh"
mkdir -p "$out"
build_harness "$out"
export HEADLESS_OPTIONS=vitaquakeiii_resolution=480x272
preload=HEADLESS_PLAIN=1
if nm -D "$core" 2>/dev/null | grep -q __asan_init; then
	# (for the harness alone: sed has leaks of its own)
	preload="LD_PRELOAD=$(cc -print-file-name=libasan.so):$(cc -print-file-name=libubsan.so)"
	export ASAN_OPTIONS=detect_leaks=1
	export LSAN_OPTIONS="suppressions=$here/lsan_vulkan.supp"
	export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1"
fi

# run <name> <autoexec> <frames> [VAR=value ...]
run() {
	name=$1; cfg=$2; n=$3; shift 3
	mkdir -p "$out/$name/baseoa"
	for p in "$data"/*.pk3; do ln -sf "$p" "$out/$name/baseoa/"; done
	ln -sf "$vm" "$out/$name/baseoa/zzz-vm.pk3"
	printf "$cfg" > "$out/$name/baseoa/autoexec.cfg"
	env HEADLESS_VERBOSE=1 "$preload" "$@" $harness "$core" "$out/$name/baseoa/pak0.pk3" "$n" "$out/${name}_" $saved \
		> "$out/$name.log" 2>&1 || { tail -40 "$out/$name.log"; echo "FAIL $name"; exit 1; }
}
match='set bot_enable 1\nwait 5\nmap aggressor\nwait 60\naddbot Angelyss 4\naddbot Dark 4\n'


# Whether two frames show the same below the menu's logo, whose animation is a
# frame behind after a match; 480x272 in 24 bits, from line 76 down
same() {
	tail -c $((480 * 196 * 3)) "$1" > "$out/a.raw"
	tail -c $((480 * 196 * 3)) "$2" | cmp -s "$out/a.raw" -
}

# restarted <name> <autoexec> <frames> <first restart> <VAR=value ...>: just
# before the restart the menu is not on screen, at the end it is
restarted() {
	name=$1; cfg=$2; n=$3; at=$4; shift 4
	saved="$((at - 1)) $((n - 1))"
	run "$name" "$cfg" "$n" "$@"
	saved=
	if same "$out/menu_$((at - 1)).ppm" "$out/${name}_$((at - 1)).ppm"; then
		echo "FAIL $name: nothing to restart from"; exit 1
	fi
	if ! same "$out/menu_$((n - 1)).ppm" "$out/${name}_$((n - 1)).ppm"; then
		echo "FAIL $name: not in the main menu after a restart"; exit 1
	fi
}
saved="39 59 99 119 299 399"
run menu '' 400
restarted match "$match" 400 300 HEADLESS_RESTART=300
restarted twice "$match" 400 300 HEADLESS_RESTART=300,301
restarted runahead "$match" 400 300 HEADLESS_RESTART=300 HEADLESS_RUNAHEAD=3:399
restarted video 'wait 5\ncinematic idlogo.RoQ\n' 120 40 HEADLESS_RESTART=40
# while a demo is recorded, which must be left whole; then from that demo
restarted demo "${match}wait 60\nrecord restart\n" 400 300 HEADLESS_RESTART=300
restarted demo 'wait 5\ndemo restart\n' 120 60 HEADLESS_RESTART=60
grep -aq "Demo file: demos/restart" "$out/demo.log" || { echo "FAIL demo: none was recorded"; exit 1; }
restarted console 'wait 5\ntoggleconsole\n' 120 60 HEADLESS_RESTART=60
restarted submenu 'wait 5\nlevelselect\n' 120 60 HEADLESS_RESTART=60
# a map still waiting to be started is not started
saved=299
run waiting 'wait 200\nmap aggressor\n' 300 HEADLESS_RESTART=60
if ! same "$out/menu_299.ppm" "$out/waiting_299.ppm"; then
	echo "FAIL waiting: a command from before the restart still ran"; exit 1
fi
# and the menu it leaves starts the next match: SINGLE PLAYER, up to FIGHT, FIGHT
saved=599
run again "$match" 600 HEADLESS_RESTART=300 \
	HEADLESS_PAD="330:a 334:- 360:up 364:- 390:a 394:- 420:a 424:-"
if ! sed -n '/^restart:/,$p' "$out/again.log" | grep -q "Server Initialization"; then
	echo "FAIL again: no match starts from the menu after a restart"; exit 1
fi
echo "ok   $(basename "$core") restarts into the main menu"

# Another game loaded without the core being loaded again, as where it is
# linked into the frontend: a match after the menu, and after another match,
# is the match that it is alone, in every frame and in its sound
saved=190
run alone "$match" 200 HEADLESS_HASHES="$out/alone.txt"
for d in then1 then2; do
	mkdir -p "$out/$d/baseoa"
	for p in "$data"/*.pk3 "$out/alone/baseoa/autoexec.cfg"; do ln -sf "$(readlink -f "$p")" "$out/$d/baseoa/"; done
	ln -sf "$vm" "$out/$d/baseoa/zzz-vm.pk3"
done
saved=99
run then '' 100 HEADLESS_THEN="$out/then1/baseoa/pak0.pk3:$out/then2/baseoa/pak0.pk3" HEADLESS_HASHES="$out/then.txt"
sed 's/^0 //' "$out/alone.txt" > "$out/alone_game.txt"
for n in 1 2; do
	sed -n "s/^$n //p" "$out/then.txt" > "$out/then_game.txt"
	if ! cmp -s "$out/alone_game.txt" "$out/then_game.txt"; then
		echo "FAIL then: a frame of the match or its sound is another after another game"; exit 1
	fi
done
for n in 1190 2190; do
	if ! cmp -s "$out/alone_190.ppm" "$out/then_$n.ppm"; then
		echo "FAIL then: the match is another one after another game"; exit 1
	fi
done
echo "ok   $(basename "$core") plays one game after another"

# ...and after one that is left as it starts, that quits itself, or that
# cannot start: what shut itself down has to be let go of all the same. (With
# its variables left in the list the next game wrote a config without end: no
# file gets to be large here. The limit is 2 GB and not less, as lavapipe has
# its video memory in a file, 200 MB and more of it where a game of Direct3D 12
# follows another.)
mkdir -p "$out/nothing/baseoa"
: > "$out/nothing/baseoa/pak0.pk3"
for first in early quits nothing; do
	case $first in
	early) cfg=; n=3 ;;
	quits) cfg='wait 30\nquit\n'; n=100 ;;
	nothing) cfg=; n=20 ;;
	esac
	mkdir -p "$out/$first/baseoa"
	if [ $first != nothing ]; then
		for p in "$data"/*.pk3; do ln -sf "$p" "$out/$first/baseoa/"; done
		ln -sf "$vm" "$out/$first/baseoa/zzz-vm.pk3"
	fi
	printf "$cfg" > "$out/$first/baseoa/autoexec.cfg"
	(
		ulimit -f 4000000
		env "$preload" HEADLESS_THEN="$out/then1/baseoa/pak0.pk3" HEADLESS_HASHES="$out/$first.txt" timeout 600 \
			$harness "$core" "$out/$first/baseoa/pak0.pk3" $n "$out/${first}_" > "$out/$first.log" 2>&1
	) || true
	sed -n "s/^1 //p" "$out/$first.txt" > "$out/then_game.txt"
	if grep -q "Sanitizer\|runtime error" "$out/$first.log" || ! cmp -s "$out/alone_game.txt" "$out/then_game.txt"; then
		tail -5 "$out/$first.log"
		echo "FAIL $first: the match is another one after it"; exit 1
	fi
done
echo "ok   $(basename "$core") plays a game after one that was left early, that quit and that could not start"

# ...and on another API than the game before it (the OpenGL and Vulkan ones of
# a Linux core where Vulkan is asked for, the three Direct3D ones of a Windows
# core where Direct3D 12 is): what it is there alone, in every frame
apis=
case "$core" in
*.dll) [ -z "$HEADLESS_D3D12" ] || apis="d3d9 d3d11 d3d12" ;;
*) [ -z "$HEADLESS_VULKAN" ] || apis="gl vulkan" ;;
esac
if [ -n "$apis" ]; then
	unset HEADLESS_VULKAN HEADLESS_D3D12
	saved=190
	content="$out/then1/baseoa/pak0.pk3"
	for a in $apis; do
		case $a in
		gl) set -- HEADLESS_GL=1 ;;
		*) set -- "HEADLESS_$(echo "$a" | tr a-z A-Z)=2" ;;
		esac
		run "alone_$a" "$match" 200 HEADLESS_HASHES="$out/alone_$a.txt" "$@"
	done
	# (the last run's API is the first of these)
	list=; contents=
	for a in $apis $apis; do
		list="$list${list:+:}$a"; contents="$contents${contents:+:}$content"
	done
	saved=99
	run apis '' 100 HEADLESS_THEN="$contents" HEADLESS_THEN_APIS="$list" HEADLESS_HASHES="$out/apis.txt" "$@"
	n=0
	for a in $apis $apis; do
		n=$((n + 1))
		sed 's/^0 //' "$out/alone_$a.txt" > "$out/alone_game.txt"
		sed -n "s/^$n //p" "$out/apis.txt" > "$out/then_game.txt"
		if [ "$(cut -d' ' -f2 "$out/alone_game.txt" | sort -u | wc -l)" -lt 100 ]; then
			echo "FAIL apis: the frames on $a are all alike"; exit 1
		fi
		if ! cmp -s "$out/alone_game.txt" "$out/then_game.txt"; then
			echo "FAIL apis: the match on $a is another one after a game on another API"; exit 1
		fi
	done
	echo "ok   $(basename "$core") plays a game on each of $apis after one on another"
fi

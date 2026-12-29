#!/bin/sh
# Two of the core, each a program of its own, play over the network of this
# machine, one of them with run-ahead. A frame that is taken back must neither
# take a packet from the network nor send one: none is lost, and none comes
# twice or late.
#   online_ahead.sh <core.so> <oa-vm.pk3> <out-dir>
set -e
core=$(readlink -f "$1"); vm=$(readlink -f "$2"); out=$3
here=$(cd "$(dirname "$0")" && pwd)
data=/usr/share/games/openarena/baseoa
mkdir -p "$out"; out=$(cd "$out" && pwd)
. "$here/harness.sh"
build_harness "$out"
export HEADLESS_OPTIONS="${HEADLESS_OPTIONS:-vitaquakeiii_resolution=480x272}"
export HEADLESS_VERBOSE=1
fail() { kill $host 2>/dev/null || true; echo "FAIL $1"; exit 1; }

for n in host guest; do
	mkdir -p "$out/$n/baseoa"
	for p in "$data"/*.pk3; do ln -sf "$p" "$out/$n/baseoa/"; done
	ln -sf "$vm" "$out/$n/baseoa/zzz-vm.pk3"
	rm -f "$out/$n/baseoa/q3config.cfg"
done
printf 'set name Host\nset sv_pure 0\nset showdrop 1\nwait 5\nmap aggressor\n' > "$out/host/baseoa/autoexec.cfg"
printf 'set name Guest\nset showdrop 1\nwait 60\nconnect 127.0.0.1:27960\n' > "$out/guest/baseoa/autoexec.cfg"
$harness "$core" "$out/host/baseoa/pak0.pk3" 100000 "$out/h_" > "$out/host.log" 2>&1 &
host=$!
i=0
until grep -q "Host.* entered the game" "$out/host.log"; do
	i=$((i + 1))
	[ $i -lt 60 ] || fail "the host never started"
	sleep 1
done
HEADLESS_RUNAHEAD=200:1200 $harness "$core" "$out/guest/baseoa/pak0.pk3" 1201 "$out/g_" > "$out/guest.log" 2>&1 \
	|| fail "the guest"
grep -q "Guest.* entered the game" "$out/guest.log" || fail "the guest never came in"
! grep "Dropped\|Out of order" "$out/guest.log" "$out/host.log" | head -3 | grep . || fail "packets were lost"
kill $host 2>/dev/null || true
echo "ok   $(basename "$core") plays online with run-ahead"

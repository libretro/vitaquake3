#!/bin/sh
# Every writable global of the game translation units must be in an
# SS_REGIONS list (saved) or in savestate_globals.txt (left out, with why), or
# in savestate_globals_wolf.txt for what only Return to Castle Wolfenstein has.
# Needs the core's objects built.
#   savestate_globals.sh [core-dir]
set -e
here=$(cd "$(dirname "$0")" && pwd)
core=${1:-$here/..}
list=$here/savestate_globals.txt
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# file system, unzip and cinematics keep their own state across a load
for o in "$core"/code/qcommon/*.o "$core"/code/server/*.o "$core"/code/botlib/*.o \
	"$core"/code/client/cl_*.o "$core"/code/client/snd_*.o "$core"/code/libretro/libretro*.o "$core"/code/libretro/net_link*.o \
	"$core"/code/wolf/cl_*.o "$core"/code/wolf/botlib/*.o; do
	# (there is no code/wolf/*.o with HAVE_WOLF=0)
	case $o in *'*'*) continue ;; esac
	# the same file compiled for Return to Castle Wolfenstein counts as one
	# with it; its globals are the same but for the wolf_ (code/wolf/names.h)
	stem=$(basename "$o" .o); stem=${stem%.wolf}
	src=${o%.o}; src=${src%.wolf}.c
	case $stem in files|unzip|ioapi|cl_cin|cl_avi|cl_curl) continue ;; esac
	[ -f "$o" ] || { echo "FAIL $o not built"; exit 1; }
	# __-names are the compiler's (sanitizer bookkeeping)
	# and constants that hold pointers, .data.rel.ro, are written by the
	# loader alone; which of them are left as symbols is up to the options
	nm -f sysv "$o" | awk -F'[ |]+' -v s="$stem" '$3 ~ /^[bBdDCgGsS]$/ && $NF ~ /^\.data\.rel\.ro/ {
		n = $1; sub(/\.[0-9]+$/, "", n); sub(/^wolf_/, "", n); print s, n }' >> "$tmp/constant"
	nm "$o" | awk -v s="$stem" 'NF == 3 && $2 ~ /^[bBdDCgGsS]$/ && $3 !~ /^__/ {
		n = $3; sub(/\.[0-9]+$/, "", n); sub(/^wolf_/, "", n); print s, n }'
	sed -nE 's/.*SS_(VAR|VARLEN|FIELDS)\( *([A-Za-z_][A-Za-z0-9_]*).*/\2/p' "$src" |
		sed "s/^/$stem /" >> "$tmp/saved"
done | sort -u > "$tmp/globals"
touch "$tmp/saved" "$tmp/constant"
sort -u "$tmp/constant" -o "$tmp/constant"
lists=$list
[ ! -f "$core/code/server/sv_main.wolf.o" ] || lists="$list $here/savestate_globals_wolf.txt"
awk '!/^#/ && NF > 2 { for (i = 3; i <= NF; i++) print $1, $i }' $lists | sort -u > "$tmp/listed"
sort -u "$tmp/saved" "$tmp/listed" "$tmp/constant" > "$tmp/known"

missing=$(comm -23 "$tmp/globals" "$tmp/known")
stale=$(comm -13 "$tmp/globals" "$tmp/listed")
if [ -n "$missing" ]; then
	echo "FAIL writable globals neither saved nor listed in savestate_globals.txt:"
	echo "$missing" | sed 's/^/  /'
fi
if [ -n "$stale" ]; then
	echo "FAIL savestate_globals.txt lists globals that no longer exist:"
	echo "$stale" | sed 's/^/  /'
fi
[ -z "$missing$stale" ]
echo "ok   every game global is saved or listed as left out"

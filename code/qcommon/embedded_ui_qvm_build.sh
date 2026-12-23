#!/bin/sh
# Rebuilds the menus that the core carries, embedded_ui_qvm.h (Quake III: Arena:
# ioquake3's q3_ui) and embedded_ui_oa_qvm.h (OpenArena 0.8.8's own q3_ui):
# each at a fixed revision, with its patch applied and embedded_ui_link.inc
# added, compiled to a ui.qvm with the QVM tools (q3lcc, q3asm) of the
# OpenArena game code the tests build their modules with, linked in the game's
# own order, then deflated into the header by embedded_ui_qvm_gen.py.
#   sh embedded_ui_qvm_build.sh            writes the headers beside it
#   sh embedded_ui_qvm_build.sh <dir>      also keeps ui.qvm and ui_oa.qvm there,
#                                          and OpenArena's as it was, ui_oa_stock.qvm
set -e
ioq3_rev=2d3151f65e23f5959020ba030d68db546b6729f5
oa_rev=1006052f780ca42db9ae17ea9226e2455952fbe5
tools_rev=5478aad23b12857d265103f6aa2f5258c78799c8
here=$(cd "$(dirname "$0")" && pwd)
[ -z "$1" ] || keep=$(cd "$1" && pwd)
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT

fetch() { # <dir> <repository> <revision>
	git -C "$dir" init -q "$1"
	git -C "$dir/$1" fetch -q --depth 1 "https://github.com/$2.git" "$3"
	git -C "$dir/$1" checkout -q FETCH_HEAD
}

# compile <source tree> <out.qvm> <q3lcc options> <files, in linking order>
compile() {
	code=$dir/$1/code; qvm=$2; opts=$3; shift 3
	rm -rf "$dir/asm"; mkdir "$dir/asm"
	n=0; list=
	for f in "$@"; do
		n=$((n + 1))
		asm=$dir/asm/$(printf %02d $n)_$(basename "$f").asm
		(cd "$code/$(dirname "$f")" && "$tools/q3lcc" -DQ3_VM -S -Wf-target=bytecode -Wf-g -DUI $opts \
			-o "$asm" "$(basename "$f").c")
		list="$list $asm"
	done
	"$tools/q3asm" -vq3 -o "$qvm" $list "$code/ui/ui_syscalls.asm" > /dev/null
}

# the QVM build of the game code makes the tools on the way
fetch tools OpenArena/gamecode $tools_rev
make -C "$dir/tools" -j"$(nproc)" BUILD_GAME_SO=0 BUILD_GAME_QVM=1 BUILD_MISSIONPACK=0 >/dev/null 2>&1
tools=$(echo "$dir"/tools/build/release-*/tools)

fetch ioq3 ioquake/ioq3 $ioq3_rev
patch -s -p1 -d "$dir/ioq3" < "$here/embedded_ui_qvm.patch"
cp "$here/embedded_ui_link.inc" "$dir/ioq3/code/q3_ui/ui_link.c"
compile ioq3 "$dir/ui.qvm" "" q3_ui/ui_main game/bg_misc game/bg_lib \
	q3_ui/ui_addbots q3_ui/ui_atoms q3_ui/ui_cdkey q3_ui/ui_cinematics q3_ui/ui_confirm \
	q3_ui/ui_connect q3_ui/ui_controls2 q3_ui/ui_credits q3_ui/ui_demo2 q3_ui/ui_display \
	q3_ui/ui_gameinfo q3_ui/ui_ingame q3_ui/ui_link q3_ui/ui_loadconfig q3_ui/ui_menu \
	q3_ui/ui_mfield q3_ui/ui_mods q3_ui/ui_network q3_ui/ui_options q3_ui/ui_playermodel \
	q3_ui/ui_players q3_ui/ui_playersettings q3_ui/ui_preferences q3_ui/ui_qmenu \
	q3_ui/ui_removebots q3_ui/ui_saveconfig q3_ui/ui_serverinfo q3_ui/ui_servers2 \
	q3_ui/ui_setup q3_ui/ui_sound q3_ui/ui_sparena q3_ui/ui_specifyserver q3_ui/ui_splevel \
	q3_ui/ui_sppostgame q3_ui/ui_spskill q3_ui/ui_startserver q3_ui/ui_team \
	q3_ui/ui_teamorders q3_ui/ui_video qcommon/q_math qcommon/q_shared
python3 "$here/embedded_ui_qvm_gen.py" "$dir/ui.qvm" embedded_ui_qvm "Quake III: Arena" > "$here/embedded_ui_qvm.h"

# openarena <out.qvm> [q3_ui/ui_link]
openarena() {
	compile oa "$1" "-DUI_LINK_OPENARENA" q3_ui/ui_main game/bg_misc game/bg_lib \
		q3_ui/ui_addbots q3_ui/ui_atoms q3_ui/ui_cdkey q3_ui/ui_challenges q3_ui/ui_cinematics \
		q3_ui/ui_confirm q3_ui/ui_connect q3_ui/ui_controls2 q3_ui/ui_credits q3_ui/ui_demo2 \
		q3_ui/ui_display q3_ui/ui_firstconnect q3_ui/ui_gameinfo q3_ui/ui_ingame $2 \
		q3_ui/ui_loadconfig q3_ui/ui_menu q3_ui/ui_mfield q3_ui/ui_mods q3_ui/ui_network \
		q3_ui/ui_options q3_ui/ui_password q3_ui/ui_playermodel q3_ui/ui_players \
		q3_ui/ui_playersettings q3_ui/ui_preferences q3_ui/ui_qmenu q3_ui/ui_removebots \
		q3_ui/ui_saveconfig q3_ui/ui_serverinfo q3_ui/ui_servers2 q3_ui/ui_setup \
		q3_ui/ui_sound q3_ui/ui_sparena q3_ui/ui_specifyserver q3_ui/ui_splevel \
		q3_ui/ui_sppostgame q3_ui/ui_spskill q3_ui/ui_startserver q3_ui/ui_team \
		q3_ui/ui_teamorders q3_ui/ui_video q3_ui/ui_votemenu q3_ui/ui_votemenu_fraglimit \
		q3_ui/ui_votemenu_timelimit q3_ui/ui_votemenu_gametype q3_ui/ui_votemenu_kick \
		q3_ui/ui_votemenu_map q3_ui/ui_votemenu_custom qcommon/q_math qcommon/q_shared
}
fetch oa OpenArena/gamecode $oa_rev
[ -z "$keep" ] || openarena "$keep/ui_oa_stock.qvm"
patch -s -p1 -d "$dir/oa" < "$here/embedded_ui_oa_qvm.patch"
cp "$here/embedded_ui_link.inc" "$dir/oa/code/q3_ui/ui_link.c"
openarena "$dir/ui_oa.qvm" q3_ui/ui_link
python3 "$here/embedded_ui_qvm_gen.py" "$dir/ui_oa.qvm" embedded_ui_oa_qvm "OpenArena 0.8.8" > "$here/embedded_ui_oa_qvm.h"

[ -z "$keep" ] || cp "$dir/ui.qvm" "$dir/ui_oa.qvm" "$keep/"
echo "wrote $here/embedded_ui_qvm.h and embedded_ui_oa_qvm.h"

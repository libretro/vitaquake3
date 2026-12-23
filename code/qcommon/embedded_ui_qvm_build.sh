#!/bin/sh
# Rebuilds embedded_ui_qvm.h: ioquake3's q3_ui at a fixed revision, with
# embedded_ui_qvm.patch applied, compiled to a vq3 ui.qvm with the QVM
# tools (q3lcc, q3asm) of the OpenArena game code the tests build their
# modules with, linked in ioquake3's own order, then deflated into the
# header by embedded_ui_qvm_gen.py.
#   sh embedded_ui_qvm_build.sh            writes embedded_ui_qvm.h beside it
#   sh embedded_ui_qvm_build.sh out.qvm    also keeps the ui.qvm
set -e
ioq3_rev=2d3151f65e23f5959020ba030d68db546b6729f5
oa_rev=5478aad23b12857d265103f6aa2f5258c78799c8
here=$(cd "$(dirname "$0")" && pwd)
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT

git -C "$dir" init -q oa
git -C "$dir/oa" fetch -q --depth 1 https://github.com/OpenArena/gamecode.git $oa_rev
git -C "$dir/oa" checkout -q FETCH_HEAD
# its QVM build makes the tools on the way
make -C "$dir/oa" -j"$(nproc)" BUILD_GAME_SO=0 BUILD_GAME_QVM=1 BUILD_MISSIONPACK=0 >/dev/null 2>&1
tools=$(echo "$dir"/oa/build/release-*/tools)

git -C "$dir" init -q ioq3
git -C "$dir/ioq3" fetch -q --depth 1 https://github.com/ioquake/ioq3.git $ioq3_rev
git -C "$dir/ioq3" checkout -q FETCH_HEAD
patch -s -p1 -d "$dir/ioq3" < "$here/embedded_ui_qvm.patch"

code=$dir/ioq3/code
n=0
for f in q3_ui/ui_main.c game/bg_misc.c game/bg_lib.c q3_ui/ui_addbots.c q3_ui/ui_atoms.c \
	q3_ui/ui_cdkey.c q3_ui/ui_cinematics.c q3_ui/ui_confirm.c q3_ui/ui_connect.c \
	q3_ui/ui_controls2.c q3_ui/ui_credits.c q3_ui/ui_demo2.c q3_ui/ui_display.c \
	q3_ui/ui_gameinfo.c q3_ui/ui_ingame.c q3_ui/ui_link.c q3_ui/ui_loadconfig.c q3_ui/ui_menu.c \
	q3_ui/ui_mfield.c q3_ui/ui_mods.c q3_ui/ui_network.c q3_ui/ui_options.c \
	q3_ui/ui_playermodel.c q3_ui/ui_players.c q3_ui/ui_playersettings.c \
	q3_ui/ui_preferences.c q3_ui/ui_qmenu.c q3_ui/ui_removebots.c q3_ui/ui_saveconfig.c \
	q3_ui/ui_serverinfo.c q3_ui/ui_servers2.c q3_ui/ui_setup.c q3_ui/ui_sound.c \
	q3_ui/ui_sparena.c q3_ui/ui_specifyserver.c q3_ui/ui_splevel.c q3_ui/ui_sppostgame.c \
	q3_ui/ui_spskill.c q3_ui/ui_startserver.c q3_ui/ui_team.c q3_ui/ui_teamorders.c \
	q3_ui/ui_video.c qcommon/q_math.c qcommon/q_shared.c; do
	n=$((n + 1))
	asm=$dir/$(printf %02d $n)_$(basename "${f%.c}").asm
	(cd "$code/$(dirname "$f")" && "$tools/q3lcc" -DQ3_VM -S -Wf-target=bytecode -Wf-g -DUI \
		-o "$asm" "$(basename "$f")")
	echo "$asm" >> "$dir/list"
done
echo "$code/ui/ui_syscalls.asm" >> "$dir/list"
"$tools/q3asm" -vq3 -o "$dir/ui.qvm" $(cat "$dir/list") >/dev/null

python3 "$here/embedded_ui_qvm_gen.py" "$dir/ui.qvm" > "$here/embedded_ui_qvm.h"
[ -z "$1" ] || cp "$dir/ui.qvm" "$1"
echo "wrote $here/embedded_ui_qvm.h"

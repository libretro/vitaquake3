#!/bin/sh
# Builds OpenArena's game modules as QVMs (Debian ships only native ones)
# and packs them into <out.pk3>.
#   oa_qvms.sh <out.pk3>
set -e
rev=5478aad23b12857d265103f6aa2f5258c78799c8
out=$(readlink -f "$1")
dir=$(mktemp -d)
git -C "$dir" init -q
git -C "$dir" fetch -q --depth 1 https://github.com/OpenArena/gamecode.git $rev
git -C "$dir" checkout -q FETCH_HEAD
make -C "$dir" -j"$(nproc)" BUILD_GAME_SO=0 BUILD_GAME_QVM=1 BUILD_MISSIONPACK=0 >/dev/null
cd "$dir"/build/release-*/oax
python3 -c "import sys, zipfile
z = zipfile.ZipFile(sys.argv[1], 'w', zipfile.ZIP_DEFLATED)
for n in ('vm/ui.qvm', 'vm/cgame.qvm', 'vm/qagame.qvm'): z.write(n, n)
z.close()" "$out"
rm -rf "$dir"

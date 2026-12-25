#!/bin/sh
# The Metal renderer (macOS, iOS, tvOS) off a Mac: the core is built for the
# computer with HAVE_METAL=1 METAL_HEADERS=tests/metal, and drawn with on a
# stand-in for Metal and the Objective-C runtime (tests/metal/mtlsim.c), which
# runs the AIR the core carries as this machine's code and fails the run for a
# rule of Metal's that is broken. Its pictures must be near those of OpenGL;
# no pipeline state may be made at a draw; then the frontend at other paces, a
# GPU that is not Apple's, a device lost and another given in the middle of a
# match, and the frontend's Restart.
#   metal.sh <core.so> <oa-vm.pk3> <out-dir> <render_smoke.sh's out-dir with OpenGL>
# Whether Apple's Metal takes the AIR only a Mac shows: the Apple workflow.
set -e
core=$1; vm=$2; out=$3; ref=$4
here=$(cd "$(dirname "$0")" && pwd)
export HEADLESS_METAL=${HEADLESS_METAL:-3}
export HEADLESS_VERBOSE=1
mkdir -p "$out"
# the AIR in the tree is made of the shaders in the tree
python3 - "$here/../code/renderergl1" <<'P'
import hashlib, re, sys
text = open(sys.argv[1] + '/tr_mtl_air.h').read()
made = re.findall(r'/\* (\w+): ([\w.]+) - made by .*\n.*\n \* source-sha256: (\w+)', text)
if len(made) != 16:
    sys.exit('FAIL: tr_mtl_air.h has %d functions, not 16' % len(made))
for name, source, digest in made:
    if hashlib.sha256(open(sys.argv[1] + '/vk_shaders/' + source, 'rb').read()).hexdigest() != digest:
        sys.exit('FAIL: %s in tr_mtl_air.h is older than vk_shaders/%s: run mtl_shaders/compile.sh' % (name, source))
P
run() {
	# run <name> <what> [render_smoke.sh's arguments]
	name=$1; what=$2
	sh "$here/render_smoke.sh" "$core" "$vm" "$out/$name" > "$out/$name.log" 2>&1 \
		|| { grep -a -v 'Detected\|good candidate\|^Scanning\|^Found' "$out/$name.log" | tail -40; echo "FAIL $(basename "$core"): Metal, $what"; exit 1; }
	if grep -a 'was made at a draw' "$out/$name.log"; then
		echo "FAIL $(basename "$core"): Metal, $what: pipeline states made in the middle of the game"; exit 1
	fi
}
run draw "the menu, a map and a cinematic"
python3 - "$ref" "$out/draw" <<'P'
import os, sys
def ppm(path):
    data = open(path, 'rb').read().split(b'\n', 3)
    return data[1], data[3]
bad = 0
for name in sorted(n for n in os.listdir(sys.argv[2]) if n.endswith('.ppm')):
    a, b = (ppm(os.path.join(d, name)) for d in sys.argv[1:3])
    if a[0] != b[0]:
        sys.exit('FAIL %s: another size' % name)
    d = [abs(x - y) for x, y in zip(a[1], b[1])]
    off, far = sum(d) / len(d), 100.0 * sum(1 for x in d if x > 32) / len(d)
    # (two rasterizers: edges and the levels of a texture fall a little apart)
    print('     %s: %.3f away on average, %.3f%% of it far off' % (name, off, far))
    bad += off > 2.5 or far > 0.5
sys.exit('FAIL: the pictures are not the same' if bad else 0)
P
# one sync index, as few as there can be; the GPU as late as the core has
# slots for; frames skipped as in fast-forward; a GPU with memory of its own
HEADLESS_METAL=1 run one "one sync index"
HEADLESS_METAL=4 HEADLESS_METAL_LAG=6 run late "a late GPU"
HEADLESS_METAL_SKIP=4 run skip "frames skipped"
MTLSIM_TILED=0 run apart "depth not in the tiles' memory"
for name in one late skip apart; do
	for p in "$out"/draw/*.ppm; do
		cmp -s "$p" "$out/$name/$(basename "$p")" || { echo "FAIL $(basename "$core"): Metal, $name: $(basename "$p") is another picture"; exit 1; }
	done
done
# a mod's model that is moved by joints: its pipeline states are made with it
python3 "$here/metal/iqm_pak.py" "$out/iqm.pk3"
SMOKE_PAK=$(readlink -f "$out/iqm.pk3") run iqm "a model with joints"
grep -a -q 'bones_vert [1-9]' "$out/iqm.log" || { echo "FAIL $(basename "$core"): Metal: no model was moved by joints"; exit 1; }
# the frontend's device lost and made again mid-map
HEADLESS_CONTEXT_RESET=200 "$out/draw/retro_headless" "$core" "$out/draw/map/baseoa/pak0.pk3" 300 "$out/reset_" 299 > "$out/reset.log" 2>&1 \
	|| { grep -a -v 'Detected\|good candidate\|^Scanning\|^Found' "$out/reset.log" | tail -40; echo "FAIL $(basename "$core"): Metal, a context lost"; exit 1; }
grep -a -h '^metal: [0-9]' "$out/draw.log" "$out/reset.log" | sed 's/^/     /'
sh "$here/restart.sh" "$core" "$vm" "$out/restart"
echo "ok   $(basename "$core") draws with Metal's stand-in as with OpenGL"

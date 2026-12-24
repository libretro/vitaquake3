#!/bin/sh
# The deko3d renderer (Switch, Switch 2) off the console: the core is built for
# the computer with HAVE_DEKO3D=1 (HAVE_GLES=1 too, for renderergl1 beside
# renderergl2 as the Switch 2 has it), and drawn with on a stand-in for deko3d
# (tests/deko3d/model.c), which runs the shaders' GLSL on libOSMesa and fails
# the run for a rule of deko3d's that is broken. Its pictures must be those
# of OpenGL, or of another renderer; then a device lost and another given in the
# middle of a match, and the frontend's Restart.
#   deko3d.sh <core.so> <oa-vm.pk3> <out-dir> <render_smoke.sh's out-dir with OpenGL>
# DKSH2=-DDKSH2 for a core with the Switch 2's shaders (CC="cc -D__SWITCH2__").
set -e
core=$1; vm=$2; out=$3; ref=$4
here=$(cd "$(dirname "$0")" && pwd)
# (three frames on their way at once: RetroArch has two)
export HEADLESS_DEKO3D=${HEADLESS_DEKO3D:-3}
mkdir -p "$out"
sh "$here/render_smoke.sh" "$core" "$vm" "$out" > "$out/log" 2>&1 || { tail -40 "$out/log"; echo "FAIL $(basename "$core"): deko3d"; exit 1; }
python3 - "$ref" "$out" <<'P'
import os, sys
def ppm(path):
    data = open(path, 'rb').read().split(b'\n', 3)
    return data[1], data[3]
bad = 0
for name in sorted(n for n in os.listdir(sys.argv[2]) if n.endswith('.ppm')):
    a, b = (ppm(os.path.join(d, name)) for d in sys.argv[1:3])
    if a[0] != b[0]:
        sys.exit('FAIL %s: another size' % name)
    off = sum(abs(x - y) for x, y in zip(a[1], b[1])) / len(a[1])
    # (a cinematic is scaled down and rounded otherwise by OpenGL's own path)
    print('     %s: %.4f away on average' % (name, off))
    bad += off > (1.5 if name.startswith('cin') else 0.05)
sys.exit('FAIL: the pictures are not the same' if bad else 0)
P
HEADLESS_CONTEXT_RESET=200 "$out/retro_headless" "$core" "$out/map/baseoa/pak0.pk3" 300 "$out/reset_" 299 > "$out/reset.log" 2>&1 \
	|| { tail -40 "$out/reset.log"; echo "FAIL $(basename "$core"): deko3d, a context lost"; exit 1; }
grep '^deko3d:' "$out/log" "$out/reset.log" | sed 's/^[^:]*:/     /'
sh "$here/restart.sh" "$core" "$vm" "$out/restart"
echo "ok   $(basename "$core") draws with deko3d as with OpenGL"

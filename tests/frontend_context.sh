#!/bin/sh
# Runs a GL2/GLES core as a frontend with a single GL context runs it: the
# core is refused a shared context, must hand over each frame with nothing
# enabled or bound, and must draw the same pictures as with a shared context
# although the harness leaves junk state behind after every frame.
#   frontend_context.sh <core.so> <oa-vm.pk3> <out-dir> [shared-run-dir]
# shared-run-dir: render_smoke.sh's output for the same core, if already run.
set -e
core=$1; vm=$2; out=$3; shared=$4
here=$(cd "$(dirname "$0")" && pwd)
if [ -z "$shared" ]; then
	shared=$out/shared
	sh "$here/render_smoke.sh" "$core" "$vm" "$shared" > /dev/null
fi
HEADLESS_FRONTEND_CONTEXT=1 sh "$here/render_smoke.sh" "$core" "$vm" "$out/frontend" > /dev/null
n=0
for f in "$shared"/*.ppm; do
	if ! cmp -s "$f" "$out/frontend/$(basename "$f")"; then
		echo "FAIL $(basename "$core"): $(basename "$f") differs when drawn in the frontend's context"
		exit 1
	fi
	n=$((n + 1))
done
[ "$n" -gt 0 ] || { echo "FAIL $(basename "$core"): no frames to compare"; exit 1; }
echo "ok   $(basename "$core") hands over and takes back the frontend's context"

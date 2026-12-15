#!/bin/sh
# glFinish may only appear in RB_ShowImages (a debug timing view): the
# frontend owns GPU sync, so a renderer must never block on it.
root=${1:-..}
bad=$(awk '
	/^[A-Za-z].*\(/ && !/;[ \t]*$/ { fn = $0 }
	/qglFinish[ \t]*\(/ && fn !~ /RB_ShowImages/ { print FILENAME ":" FNR ": " $0 }
' "$root"/code/renderergl1/*.c "$root"/code/renderergl2/*.c)
if [ -n "$bad" ]; then
	echo "FAIL glFinish outside RB_ShowImages:"
	echo "$bad"
	exit 1
fi
echo "ok   no glFinish outside RB_ShowImages"

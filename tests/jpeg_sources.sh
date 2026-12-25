#!/bin/sh
# JPEG goes through libretro-common's rjpeg alone: no libjpeg header may be
# picked up (a system jpeglib.h against a bundled library broke every .jpg
# on Switch 2).
root=${1:-..}
bad=$(grep -rln 'jpeglib\.h\|jpeg_create_\|jpeg_std_error' "$root"/code --include='*.[ch]')
if [ -n "$bad" ]; then
	echo "FAIL libjpeg use in:"
	echo "$bad"
	exit 1
fi
echo "ok   JPEG through rjpeg only"

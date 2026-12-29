#!/bin/sh
# Builds and runs disctest: natively, and for Windows under wine when a
# mingw-w64 compiler and wine are there. Run from the repository root.
#    CC=..., CFLAGS=... (say, sanitizers) apply to the native build.
CORE=vitaquake3
DISC=code/libretro
LC=code/libretro-common
set -e
T=${TMPDIR:-/tmp}/disctest.$$
mkdir -p "$T"
trap 'rm -rf "$T"' EXIT

SRC="tests/disc/disctest.c $DISC/disc.c $DISC/inno.c
 $LC/compat/compat_posix_string.c $LC/compat/compat_snprintf.c $LC/compat/compat_strcasestr.c
 $LC/compat/compat_strl.c $LC/compat/fopen_utf8.c $LC/encodings/encoding_crc32.c $LC/encodings/encoding_deflate.c
 $LC/encodings/encoding_utf.c $LC/features/features_cpu.c $LC/file/file_path.c
 $LC/file/file_path_io.c $LC/file/retro_dirent.c $LC/streams/file_stream.c
 $LC/string/rstrtod.c $LC/string/stdstring.c $LC/time/rtime.c $LC/vfs/vfs_implementation.c
 $LC/formats/rar/rrar_archive.c $LC/formats/rar/rrar_ppmd7.c $LC/formats/7z/r7z_archive.c
 $LC/formats/7z/r7z_bcj2.c $LC/formats/7z/r7z_filters.c $LC/formats/7z/r7z_lzma.c
 $LC/formats/7z/r7z_lzma2.c $LC/formats/7z/r7z_lzma_stream.c"
INC="-I$LC/include -I$DISC"
DEF="-D__LIBRETRO__ -DHAVE_RAR -DHAVE_7ZIP"

python3 tests/disc/make_discs.py "$T/discs" $CORE
${CC:-cc} -O1 -g $CFLAGS $DEF $INC $SRC -o "$T/disctest" -lm -lpthread
"$T/disctest" "$T/discs"
for image in cab64.iso cabsplit.iso cabmarked.iso cabsixsplit.iso plain.iso long.iso cab.bin set_1.iso bare.zip dir.zip dir.rar dir.7z setup.exe setup2.exe setup0.exe sliced.exe slices.exe parts.exe iso.zip split.part1.rar cooked.cue music.cue list.m3u; do
   "$T/disctest" "$T/discs" "$image" ${DAMAGED:-150}
done

MINGW=${MINGW:-x86_64-w64-mingw32-gcc}
WINE=${WINE:-}
if [ -z "$WINE" ]; then
   for w in /usr/lib/wine/wine64 wine64 wine; do
      if command -v "$w" >/dev/null 2>&1; then WINE=$w; break; fi
   done
fi
if [ -n "$WINE" ] && command -v "$MINGW" >/dev/null 2>&1; then
   "$MINGW" -O1 $DEF $INC $SRC -o "$T/disctest.exe" -lm -static
   (cd "$T" && WINEDEBUG=${WINEDEBUG:--all} "$WINE" ./disctest.exe discs)
else
   echo "disctest: no mingw-w64 or no wine - Windows not run"
fi

# Sourced by the test scripts: builds tests/retro_headless.c for the core
# given - natively for a .so, with MinGW for a Windows .dll - into $1, and
# sets $harness to the command that runs it (a .dll's under ${WINE:-wine}).
build_harness() {
	inc="-I$here/../code/libretro-common/include -I$here/../code/khronos"
	case "$core" in
	*.dll)
		x86_64-w64-mingw32-gcc -O2 -Wall -Wno-unused-variable $inc "$here/retro_headless.c" \
			-o "$1/retro_headless.exe" -ld3d9 -ld3d11 -ld3d12
		harness="${WINE:-wine} $1/retro_headless.exe" ;;
	*)
		cc -O2 -Wall $inc "$here/retro_headless.c" -o "$1/retro_headless" -ldl -lEGL
		harness="$1/retro_headless" ;;
	esac
}

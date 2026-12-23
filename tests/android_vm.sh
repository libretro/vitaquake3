#!/bin/sh
# vm_jit_test with the Android NDK, static against bionic: the x86-64 one runs
# on this machine, the ARM64 one under qemu-aarch64 (Debian: qemu-user). Both
# must have a QVM compiler.
#   sh tests/android_vm.sh /path/to/ndk outdir
set -e
bin=$1/toolchains/llvm/prebuilt/linux-x86_64/bin
out=$2
code=$(dirname "$0")/../code
mkdir -p "$out"
for arch in x86_64 aarch64; do
	"$bin/$arch-linux-android21-clang" -O2 -Wall -fno-math-errno -fno-emulated-tls -std=gnu99 -static \
		-D__LIBRETRO__ -DANDROID -DBOTLIB -DARCH_STRING=\"$arch\" \
		-I"$code/qcommon" -I"$code/libretro-common/include" -o "$out/vm_jit_test_$arch" \
		"$(dirname "$0")/vm_jit_test.c" "$code/qcommon/vm_interpreted.c" "$code/qcommon/vm_jit.c" \
		"$code/qcommon/vm_x86_64.c" "$code/qcommon/vm_aarch64.c" -lm
	run=
	[ "$arch" = "$(uname -m)" ] || run=qemu-$arch
	$run "$out/vm_jit_test_$arch" > "$out/$arch.txt" || { cat "$out/$arch.txt"; exit 1; }
	tail -n 1 "$out/$arch.txt"
	if grep -q 'no QVM compiler' "$out/$arch.txt"; then
		echo "android_vm: no QVM compiler on $arch"
		exit 1
	fi
done
echo "android_vm: ok"

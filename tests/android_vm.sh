#!/bin/sh
# vm_jit_test with the Android NDK, static against bionic: the x86 ones run on
# this machine, the ARM64 and ARMv7 ones under qemu (Debian: qemu-user), and
# the ARM64 one again with its executable memory got as on the Switch
# (switch_jit). All must have a QVM compiler.
#   sh tests/android_vm.sh /path/to/ndk outdir
set -e
bin=$1/toolchains/llvm/prebuilt/linux-x86_64/bin
out=$2
code=$(dirname "$0")/../code
mkdir -p "$out"
for target in x86_64 aarch64 aarch64-switch arm i686; do
	arch=${target%-switch}
	flags=
	[ "$arch" = "$target" ] || flags="-DVMJIT_LIBNX -I$(dirname "$0")/switch_jit"
	cc=$arch-linux-android21-clang
	[ "$arch" = arm ] && cc=armv7a-linux-androideabi21-clang
	"$bin/$cc" -O2 -Wall -fno-math-errno -fno-emulated-tls -std=gnu99 -static \
		-DVM_LOOP_LIMIT=0x100000 -D__LIBRETRO__ -DANDROID -DBOTLIB -DARCH_STRING=\"$arch\" \
		$flags -I"$code/qcommon" -I"$code/libretro-common/include" -o "$out/vm_jit_test_$target" \
		"$(dirname "$0")/vm_jit_test.c" "$code/qcommon/vm_interpreted.c" "$code/qcommon/vm_jit.c" \
		"$code/qcommon/vm_x86_64.c" "$code/qcommon/vm_aarch64.c" \
		"$code/qcommon/vm_armv7.c" "$code/qcommon/vm_x86.c" -lm
	run=
	case "$(uname -m)-$arch" in
	x86_64-i686|"$arch-$arch") ;;
	*) run=qemu-$arch ;;
	esac
	$run "$out/vm_jit_test_$target" > "$out/$target.txt" || { cat "$out/$target.txt"; exit 1; }
	tail -n 1 "$out/$target.txt"
	if grep -q 'no QVM compiler' "$out/$target.txt"; then
		echo "android_vm: no QVM compiler on $target"
		exit 1
	fi
done
echo "android_vm: ok"

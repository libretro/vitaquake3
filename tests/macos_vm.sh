#!/bin/sh
# vm_jit_test on ARM64 macOS, signed as RetroArch is: with the hardened
# runtime, under which only memory from MAP_JIT can be made executable, and
# the entitlement for that. It must have a QVM compiler.
#   sh tests/macos_vm.sh outdir
set -e
out=$1
dir=$(dirname "$0")
code=$dir/../code
mkdir -p "$out"
cat > "$out/jit.entitlements" <<'X'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>com.apple.security.cs.allow-jit</key>
	<true/>
</dict>
</plist>
X
clang -arch arm64 -O2 -Wall -fno-math-errno -std=gnu99 -DVM_LOOP_LIMIT=0x100000 -D__LIBRETRO__ -DBOTLIB -DARCH_STRING=\"aarch64\" \
	-I"$code/qcommon" -I"$code/libretro-common/include" -o "$out/vm_jit_test" \
	"$dir/vm_jit_test.c" "$code/qcommon/vm_interpreted.c" "$code/qcommon/vm_jit.c" \
	"$code/qcommon/vm_x86_64.c" "$code/qcommon/vm_aarch64.c"
codesign -s - -f -o runtime --entitlements "$out/jit.entitlements" "$out/vm_jit_test"
"$out/vm_jit_test" > "$out/log.txt" || { cat "$out/log.txt"; exit 1; }
tail -n 1 "$out/log.txt"
if grep -q 'no QVM compiler' "$out/log.txt"; then
	echo "macos_vm: no QVM compiler"
	exit 1
fi
echo "macos_vm: ok"

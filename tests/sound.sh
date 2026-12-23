#!/bin/sh
# What is heard: tones as sound effects and as music at the rates that files
# have, at several output and frame rates, must come out at their pitch and
# level, on both sides, without clicks, for exactly as long as they are, and
# music must go on without a seam where it loops. A bot match must sound the
# same with run-ahead, bit for bit. (HEADLESS_AUDIO also fails on samples past
# full scale.)
#   sound.sh <core.so> <oa-vm.pk3> <out-dir>
set -e
core=$(readlink -f "$1"); vm=$(readlink -f "$2"); out=$3
here=$(cd "$(dirname "$0")" && pwd)
data=/usr/share/games/openarena/baseoa
mkdir -p "$out/snd/baseoa/sound" "$out/snd/baseoa/music"
. "$here/harness.sh"
build_harness "$out"
export HEADLESS_UNSEEN=1	# nobody looks: nothing is drawn, and it takes seconds
cc -O2 -Wall "$here/snd_tone.c" -o "$out/snd_tone" -lm
tone=$out/snd_tone
for p in "$data"/*.pk3; do ln -sf "$p" "$out/snd/baseoa/"; done
ln -sf "$vm" "$out/snd/baseoa/zzz-vm.pk3"

if nm -D "$core" 2>/dev/null | grep -q __asan_init; then
	asan="$(cc -print-file-name=libasan.so):$(cc -print-file-name=libubsan.so)"
	export ASAN_OPTIONS=detect_leaks=1
	export LSAN_OPTIONS="suppressions=$here/lsan_vulkan.supp"
	export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1"
fi

# play NAME FRAMES: with the autoexec on stdin, what is heard to NAME.f32
play() {
	cat > "$out/snd/baseoa/autoexec.cfg"
	LD_PRELOAD=$asan HEADLESS_AUDIO=$out/$1.f32 $harness "$core" "$out/snd/baseoa/pak0.pk3" \
		$2 "$out/last_" > "$out/$1.log" 2>&1 || { cat "$out/$1.log"; echo "FAIL $1"; exit 1; }
}
check() { # NAME, and what snd_tone takes
	n=$1; shift
	"$tone" check "$out/$n.f32" "$@" > "$out/$n.txt" || { cat "$out/$n.txt"; echo "FAIL $n"; exit 1; }
}

for r in 11025 22050 44100 48000 96000; do
	"$tone" make "$out/snd/baseoa/sound/t$r.wav" $r 1 16 2 1000
	"$tone" make "$out/snd/baseoa/music/t$r.wav" $r 2 16 1 1000
done
"$tone" make "$out/snd/baseoa/sound/t8bit.wav" 22050 1 8 2 1000

# rate of the file, of the output, frames a second, noise in dB
while read r o fps db; do
	export HEADLESS_OPTIONS="vitaquakeiii_audio_samplerate=$o vitaquakeiii_framerate=$fps"
	# "wait" counts two a frame: it plays from about 0.5 s on
	printf 'set s_volume 1\nwait %d\nplay sound/t%s.wav\n' $fps $r | play sfx_${r}_${o}_$fps $((fps * 3))
	check sfx_${r}_${o}_$fps $o 1000 0.248 0.7 2.4 $db
	"$tone" silent "$out/sfx_${r}_${o}_$fps.f32" $o 2.7 3 || { echo FAIL; exit 1; }
	[ $r != 8bit ] || continue
	# one second long: it loops twice in what is looked at
	printf 'set s_volume 1\nset s_musicvolume 1\nwait %d\nmusic music/t%s.wav\n' $fps $r | play music_${r}_${o}_$fps $((fps * 3))
	check music_${r}_${o}_$fps $o 1000 0.5 0.7 3 80
done <<END
11025 48000 60 45
22050 48000 60 65
44100 48000 60 80
48000 48000 60 80
96000 48000 60 75
8bit 48000 60 40
22050 32000 50 60
44100 44100 165 80
22050 96000 90 60
44100 32000 144 65
END
unset HEADLESS_OPTIONS
echo "ok   tones as sound effects and music"

bots='set bot_enable 1\nset g_spSkill 4\nwait 5\nmap aggressor\nwait 60\naddbot Angelyss 4\naddbot Dark 4\naddbot Rai 4\naddbot Tanisha 4\n'
frames=${SOUND_FRAMES:-600}
printf "$bots" | play bots $frames
export HEADLESS_RUNAHEAD=$((frames / 2)):$((frames - 1))
printf "$bots" | play bots_ahead $frames
unset HEADLESS_RUNAHEAD
cmp "$out/bots.f32" "$out/bots_ahead.f32" || { echo "FAIL run-ahead sounds different"; exit 1; }
export HEADLESS_AUDIO_S16=1
printf "$bots" | play bots_s16 $frames
grep audio: "$out/bots.log"
echo "ok   $(basename "$core") sounds the same with run-ahead"

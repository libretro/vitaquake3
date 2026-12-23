#!/bin/sh
# The core has no way to read the host's clock or calendar, or to sleep: none of
# the system's functions for it are among what the built core imports. (A DLL
# imports Sleep for MinGW's own startup code, so that one is not looked for.)
#   sh tests/no_clock.sh vitaquake3_libretro.so
#   NM=x86_64-w64-mingw32-objdump sh tests/no_clock.sh vitaquake3_libretro.dll
set -e
core=$1
case $core in
*.dll) imports=$(${NM:-x86_64-w64-mingw32-objdump} -p "$core" | sed -n 's/^[[:space:]]*[0-9a-f]*[[:space:]].*[[:space:]]\([A-Za-z_][A-Za-z0-9_]*\)$/\1/p') ;;
*)     imports=$(${NM:-nm} -D --undefined-only "$core" | sed 's/.* //; s/@.*//') ;;
esac
[ "$(echo "$imports" | wc -l)" -gt 20 ] || { echo "no_clock: cannot read what $core imports"; exit 1; }
found=$(echo "$imports" | grep -xE '_?_?(time|time32|_time32|time64|_time64|clock|clock_gettime|clock_gettime64|clock_nanosleep|gettimeofday|ftime|ftime64|_ftime64|times|timespec_get|localtime|localtime_r|_localtime32|_localtime64|_localtime64_s|localtime_s|gmtime|gmtime_r|_gmtime64|mktime|_mktime64|ctime|ctime_r|_ctime64|getrusage|nanosleep|usleep|sleep|pthread_cond_timedwait|sem_timedwait|SleepEx|GetTickCount|GetTickCount64|timeGetTime|timeBeginPeriod|QueryPerformanceCounter|QueryPerformanceFrequency|GetSystemTime|GetLocalTime|GetSystemTimeAsFileTime|GetSystemTimePreciseAsFileTime|SetWaitableTimer|SetWaitableTimerEx|mach_absolute_time)' || true)
if [ -n "$found" ]; then
	echo "no_clock: $core uses the host's clock:" $found
	exit 1
fi
echo "no_clock: ok"

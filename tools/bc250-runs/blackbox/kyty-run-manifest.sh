#!/bin/bash
# kyty-run-manifest.sh <title> [tag]: what a run starts with, one file per call: logs/run-manifest-<YYYYmmdd-HHMMSS>.txt
# (BC250/blackbox-design.md, step 0 S0b). Emulator binary (sha256-8, GNU build-id, date), kernel and its amdgpu
# parameters, sched_ext, the title's env file and its diff from the newest .bak-*, Steam up or down, which loggers run
# (with their scheduling policy: SSH starts them SCHED_IDLE), the black box agent and its armed files. Call it by hand or
# from a series script just before the launch, e.g. in a loop: ~/.local/bin/kyty-run-manifest.sh PPSA07631 "$tag" >/dev/null
# Prints the file name. Keeps the newest 300 manifests.
export LC_ALL=C
T=$1; tag=$2
[ -n "$T" ] || { echo "usage: kyty-run-manifest.sh <title> [tag]" >&2; exit 2; }
S=~/.local/share/KytyPS5-Native; L=$S/logs; B=$S/appimage/kyty_emulator; E=~/.config/KytyPS5-Native/env/$T
O=$L/run-manifest-$(date +%Y%m%d-%H%M%S).txt; k=2
while [ -e "$O" ]; do O=${O%.txt}; O=${O%-[0-9]}-$k.txt; k=$((k + 1)); done
bid() { readelf -n "$1" 2>/dev/null | awk '/Build ID/{print $3; exit}'; }
{
	echo "# run manifest $(date '+%F %T %z'), uptime $(cut -d' ' -f1 /proc/uptime), title $T${tag:+, tag $tag}"
	echo "emulator $B: sha256 $(sha256sum "$B" | cut -c1-8), build-id $(bid "$B"), $(stat -c '%s bytes, %y' "$B")"
	for p in $(pgrep -x kyty_emulator); do
		echo "emulator running: pid $p, exe $(readlink /proc/$p/exe), sha256 $(sha256sum /proc/$p/exe 2>/dev/null | cut -c1-8)"
	done
	echo "kernel $(uname -r), $(uname -v)"
	echo "cmdline amdgpu/netconsole: $(tr ' ' '\n' < /proc/cmdline | grep -E '^(amdgpu|netconsole)' | tr '\n' ' ')"
	echo "sched_ext: $(cat /sys/kernel/sched_ext/state 2>/dev/null) $(cat /sys/kernel/sched_ext/root/ops 2>/dev/null)"
	echo "netconsole module: $(lsmod | awk '$1=="netconsole"{print "loaded"; f=1} END{if(!f) print "not loaded"}'); targets: $(ls /sys/kernel/config/netconsole 2>/dev/null | tr '\n' ' ')"
	echo "steam-launcher: $(systemctl --user is-active steam-launcher.service) ($(systemctl --user is-enabled steam-launcher.service 2>/dev/null))"
	echo "MemAvailable $(awk '/MemAvailable/{print int($2/1024)}' /proc/meminfo) MiB, free on $L: $(df -h --output=avail "$L" | tail -1 | tr -d ' ')"
	echo "== loggers (pid, policy, command)"
	for p in $(pgrep -f 'kyty-memwatch2?\.sh|kyty-threadwatch\.sh|kyty-gemwatch\.sh|wolv-hangwatch\.sh|kyty-blackbox\.sh|kyty-hang-extern\.sh|kyty-mapwatch\.sh|kyty-stallwatch\.sh|kyty-dropwatch\.sh|kyty-cp-sampler\.sh|gtt-sampler\.sh'); do
		[ "$p" = $$ ] && continue
		c=$(tr '\0' ' ' < /proc/$p/cmdline 2>/dev/null); [ -n "$c" ] || continue
		case "$c" in *pgrep*|sudo*|*"sh -c"*) continue ;; esac
		echo "$p $(chrt -p $p 2>/dev/null | head -1 | sed 's/.*: //') $c"
	done
	echo "black box armed files: $(ls /dev/shm/kyty-bb 2>/dev/null | grep '^armed-' | tr '\n' ' ')"
	echo "== env file $E ($(sha256sum "$E" 2>/dev/null | cut -c1-8))"
	cat "$E" 2>/dev/null
	nb=$(ls -1t "$E".bak-* 2>/dev/null | head -1)
	if [ -n "$nb" ]; then echo "== diff from the newest backup $nb ($(stat -c %y "$nb" | cut -c1-19))"; diff -u "$nb" "$E" | tail -n +3; cmp -s "$nb" "$E" && echo "(identical)"
	else echo "== no .bak-* for this env file"; fi
} > "$O" 2>&1
ls -1t "$L"/run-manifest-*.txt 2>/dev/null | tail -n +301 | while read -r f; do rm -f -- "$f"; done
echo "$O"

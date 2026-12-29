#!/bin/sh
# KytyPS5-Native.AppImage --doctor: what this system has of what the emulator needs. Reads only; changes nothing.
set -u
fails=0 warns=0
ok() { printf '  ok    %s\n' "$*"; }
warn() { printf '  WARN  %s\n' "$*"; warns=$((warns + 1)); }
fail() { printf '  FAIL  %s\n' "$*"; fails=$((fails + 1)); }
param() { cat "/sys/module/$1/parameters/$2" 2>/dev/null; }

echo "KytyPS5-Native doctor"

echo "hardware"
gpu=
for dev in /sys/class/drm/card*/device; do
	[ "$(cat "$dev/vendor" 2>/dev/null)" = 0x1002 ] || continue
	gpu=$dev
	break
done
if [ -z "$gpu" ]; then
	fail "no AMD GPU found (/sys/class/drm)"
else
	id=$(cat "$gpu/device" 2>/dev/null)
	case $id in
	0x13fe | 0x13f9) ok "AMD BC-250 (PS5 APU, PCI id 1002:${id#0x})" ;;
	*) warn "GPU 1002:${id#0x} is not a BC-250 (1002:13fe): this build is made for the BC-250's PS5 APU" ;;
	esac
	vram=$(cat "$gpu/mem_info_vram_total" 2>/dev/null || echo 0)
	mib=$((vram / 1048576))
	if [ "$mib" -le 0 ]; then
		warn "VRAM size unknown"
	elif [ "$mib" -lt 512 ] && [ "$(param amdgpu bc250_dynamic_uma)" != 1 ]; then # the rule of beta/packaging/prepare-system.py
		warn "VRAM is ${mib} MiB, too small without amdgpu.bc250_dynamic_uma=1 (linux-cachyos-bc250): the screen's buffers run out. Add it to the kernel command line, or set 512 MiB"
	elif [ "$mib" -lt 512 ]; then
		ok "VRAM (UMA frame buffer) ${mib} MiB, with amdgpu.bc250_dynamic_uma=1"
	elif [ "$(param amdgpu bc250_dynamic_uma)" = 1 ]; then
		warn "VRAM is ${mib} MiB: 256 MiB is recommended with this kernel (BIOS: UMA Frame Buffer Size 256M), the rest is RAM the larger games need"
	elif [ "$mib" -eq 512 ]; then
		ok "VRAM (UMA frame buffer) ${mib} MiB"
	else
		warn "VRAM is ${mib} MiB: 512 MiB is recommended (BIOS: UMA Frame Buffer Size 512M), or 256 MiB with linux-cachyos-bc250 and amdgpu.bc250_dynamic_uma=1; the rest is RAM the larger games need"
	fi
fi
# Compute units as the driver counts them (KFD topology). Information only: a userspace unlock after boot (umr, as
# the BC-250 toolkits do) activates all 40 while the driver keeps reporting the fused count. With
# amdgpu.bc250_cc_write_mode=3 (linux-cachyos-bc250) the driver itself unlocks them and reports 40 (36 or 38 on some).
cus=0
for props in /sys/class/kfd/kfd/topology/nodes/*/properties; do
	n=$(awk '$1 == "simd_count" { s = $2 } $1 == "simd_per_cu" { p = $2 } END { if (s > 0 && p > 0) print int(s / p); else print 0 }' "$props" 2>/dev/null)
	[ "${n:-0}" -gt "$cus" ] && cus=$n
done
if [ "$cus" -ge 36 ]; then
	ok "$cus compute units (unlocked by the driver)"
elif [ "$cus" -gt 0 ]; then
	ok "the driver reports $cus compute units: fine if a tool unlocked them after boot (umr); otherwise amdgpu.bc250_cc_write_mode=3 (linux-cachyos-bc250) or tools/bc250-amdgpu (SteamOS) unlocks 36-40"
else
	fail "no KFD GPU node (/sys/class/kfd): amdgpu not loaded, or a kernel without KFD"
fi
gov=
for g in cyan-skillfish-governor-smu cyan-skillfish-governor cyan-skillfish-governor-tt oberon-governor; do
	systemctl is-active --quiet "$g.service" 2>/dev/null && gov=$g
done
if [ -n "$gov" ]; then
	ok "GPU clock governor $gov"
else
	warn "no GPU clock governor (cyan-skillfish-governor): the GPU then stays near 1500 MHz"
fi
mem=$(awk '/^MemTotal:/ { print int($2 / 1024) }' /proc/meminfo)
ok "RAM ${mem} MiB seen by Linux"

echo "kernel $(uname -r)"
# Explicit sync for GEM_VA (AMDGPU_VM_EXPLICIT_SYNC, Valve's kernels and linux-cachyos-bc250): without it every
# page-table update waits for all of the game's GPU work and streaming games stutter.
if uname -r | grep -q 'cachyos.*bc250'; then
	ok "linux-cachyos-bc250 kernel (explicit sync and the BC-250 amdgpu patches)"
	[ "$(param amdgpu bc250_prt_remainder)" = Y ] ||
		warn "  an older linux-cachyos-bc250 kernel: update it (fixes GPU page faults on 7.4-rc5, one GPU mapping call less per streamed map)"
elif grep -qs '^ID=steamos' /etc/os-release || uname -r | grep -qi 'valve\|neptune'; then
	ok "SteamOS (Valve) kernel: explicit sync is expected; the game log says if it is missing"
else
	warn "kernel not known to have explicit sync (AMDGPU_VM_EXPLICIT_SYNC): SteamOS's kernel and linux-cachyos-bc250 have it; others (Bazzite, distribution kernels) may not. The game log says 'this kernel takes no AMDGPU_VM_EXPLICIT_SYNC' when it is missing, and the game then stutters while streaming"
fi
# The BC-250 amdgpu extras by what the running module offers, whatever the distribution or kernel name (a
# linux-cachyos-bc250 build, or the same patches in another kernel). Information only: none of them is required.
[ "$(param amdgpu bc250_va_defer_tlb_flush)" = 1 ] && ok "  deferred TLB flushes (patch 0032; KYTY_NATIVE_GPU_VA_BATCH=1 uses them)"
[ "$(param amdgpu bc250_prt_remainder)" = Y ] && ok "  partial unmaps keep the rest mapped (patch 0033): no PRT pre-splits"
pf=$(param amdgpu bc250_fault_prefault)
[ -n "$pf" ] && ok "  $pf pages per CPU fault on GPU memory (patch 0034)"
pages=$(param ttm pages_limit)
if [ -n "$pages" ] && [ "$pages" -ge 3670016 ] 2>/dev/null; then
	ok "GTT limit ttm.pages_limit=$pages ($((pages / 262144)) GiB)"
else
	fail "ttm.pages_limit is ${pages:-unset}: add ttm.pages_limit=3670016 (14 GiB GTT) to the kernel command line, or large games stall while loading"
fi
for kv in sched_policy=2 vm_update_mode=0 cwsr_enable=0; do
	k=${kv%=*} want=${kv#*=}
	have=$(param amdgpu "$k")
	if [ "$have" = "$want" ]; then
		ok "amdgpu.$k=$have"
	else
		warn "amdgpu.$k is ${have:-unknown}, recommended amdgpu.$kv (async compute on KFD queues; games heavy on it are unplayable otherwise)"
	fi
done
lockdown=$(sed -n 's/.*\[\(.*\)\].*/\1/p' /sys/kernel/security/lockdown 2>/dev/null)
if [ -n "$lockdown" ] && [ "$lockdown" != none ]; then
	warn "kernel lockdown is on (Secure Boot): the GPU helper cannot reach the GPU registers through debugfs"
fi
if [ "$(param zswap enabled)" = Y ]; then
	case $(param zswap shrinker_enabled) in
	N) ok "zswap on, shrinker off (compressed pages stay in RAM)" ;;
	Y) warn "zswap's shrinker is on: it writes cold pages to the swap device in the background, and streaming games then stall on the disk. --install-helper turns it off" ;;
	esac
fi
mmc=$(cat /proc/sys/vm/max_map_count 2>/dev/null || echo 0)
if [ "$mmc" -ge 1048576 ]; then
	ok "vm.max_map_count=$mmc"
else
	warn "vm.max_map_count=$mmc: 1048576 or more is recommended (the emulator makes tens of thousands of mappings)"
fi

echo "access"
if id -nG | tr ' ' '\n' | grep -qx render; then
	ok "you are in the group render"
else
	fail "you are not in the group render: sudo usermod -aG render \"\$USER\" (or --install-helper), then log out and in"
fi
for node in /dev/kfd /dev/dri/renderD128; do
	if [ -r "$node" ] && [ -w "$node" ]; then
		ok "$node read/write"
	else
		fail "$node not accessible (group render, or the device is missing)"
	fi
done
if [ -S /run/kyty-lodhw.sock ]; then
	if [ -w /run/kyty-lodhw.sock ]; then
		ok "GPU helper kyty-lodhw running (/run/kyty-lodhw.sock)"
	else
		warn "kyty-lodhw runs but its socket is not yours: be in the socket's group ($(stat -c %G /run/kyty-lodhw.sock))"
	fi
else
	warn "GPU helper kyty-lodhw not running: --install-helper (LOD statistics, KFD TLB flushes, GFXOFF off while a game runs)"
fi

# KytyLink's port, when the player has switched KytyLink on
if [ "$(head -n 1 "${XDG_CONFIG_HOME:-$HOME/.config}/KytyPS5-Native/kytylink" 2>/dev/null | tr -d '[:space:]')" != network ]; then
	ok "KytyLink is off"
elif said=$(sh "$(dirname "$(readlink -f "$0")")/program/kytylink-firewall.sh" status 2>&1); then
	ok "$said"
else
	warn "$said. --install-helper opens it"
fi

echo "programs"
for prog in python3 systemd-run xprop; do
	if command -v "$prog" >/dev/null; then
		ok "$prog"
	else
		case $prog in
		xprop) warn "xprop missing: games started from Steam need it (package xorg-xprop / x11-utils)" ;;
		*) fail "$prog missing" ;;
		esac
	fi
done
if python3 -c 'import PIL' 2>/dev/null; then
	ok "python3 Pillow (PS5 .dds artwork for Steam shortcuts)"
else
	warn "python3 Pillow missing: --add-shortcuts cannot convert a game's .dds pictures (PNG ones are fine)"
fi
radv=
for f in /usr/share/vulkan/icd.d/radeon_icd*.json /etc/vulkan/icd.d/radeon_icd*.json; do
	[ -e "$f" ] && radv=$f
done
if [ -n "$radv" ]; then
	ok "Mesa RADV Vulkan driver"
else
	fail "no RADV Vulkan driver (radeon_icd*.json)"
fi

echo
if [ "$fails" -gt 0 ]; then
	echo "$fails problem(s), $warns warning(s): see the README's requirements"
	exit 1
fi
echo "no problems, $warns warning(s)"

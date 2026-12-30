#!/bin/sh
# kyty-lodhw as a system service, from the AppImage (KytyPS5-Native.AppImage --install-helper runs this as root
# through sudo or pkexec). The socket /run/kyty-lodhw.sock belongs to the group "render" (every systemd
# distribution has it); --user <name> also puts that user in it. --remove takes the service away again (the
# group membership stays). It also turns zswap's shrinker off (/etc/tmpfiles.d/kytyps5-zswap.conf): with it on, zswap
# writes cold pages out to the swap device in the background, and the emulator's threads then wait on the disk for
# them while a game streams. --remove takes that away too.
# --gpu-priority also sets up kyty-gpu-right, for KYTY_PRESENT_QUEUE_HIGH=1; without it a starter that is there is left alone. --remove takes it away.
# And it opens KytyLink's port in the firewall for the home network (kytylink-firewall.sh); --remove closes it. When that fails it says so,
# and all else is done.
set -eu
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
user= remove= priority= refused=
while [ $# -gt 0 ]; do
	case $1 in
	--user) user=${2:-}; shift 2 ;;
	--remove) remove=1; shift ;;
	--gpu-priority) priority=1; shift ;;
	*) echo "unknown option $1" >&2; exit 2 ;;
	esac
done
unit=/etc/systemd/system/kyty-lodhw.service
zswap_conf=/etc/tmpfiles.d/kytyps5-zswap.conf
zswap_param=/sys/module/zswap/parameters/shrinker_enabled
dir=$(dirname "$(readlink -f "$0")")
# SteamOS keeps /usr read-only and replaces it on updates: the helper goes under /var there. Fedora Atomic
# (Bazzite) has /usr/local as /var/usrlocal, which stays.
bin=/usr/local/bin
if [ -d /var/usrlocal ]; then
	bin=/var/usrlocal/bin
elif command -v steamos-readonly >/dev/null 2>&1 || [ ! -w /usr/local ]; then
	bin=/var/lib/kyty-lodhw
fi
if [ -n "$remove" ]; then
	systemctl disable --now kyty-lodhw.service 2>/dev/null || true
	rm -f "$unit" /usr/local/bin/kyty-lodhw /var/usrlocal/bin/kyty-lodhw /var/lib/kyty-lodhw/kyty-lodhw
	sh "$dir/kyty-gpu-right.sh" remove || true
	systemctl daemon-reload
	echo "kyty-lodhw removed"
	if [ -e "$zswap_conf" ]; then
		rm -f "$zswap_conf"
		echo "$zswap_conf removed (zswap's shrinker comes back with the next boot)"
	fi
	sh "$dir/kytylink-firewall.sh" close || true
	exit 0
fi
getent group render >/dev/null || { echo "this system has no group 'render'" >&2; exit 1; }
install -Dm755 "$dir/kyty-lodhw" "$bin/kyty-lodhw"
command -v restorecon >/dev/null 2>&1 && restorecon "$bin/kyty-lodhw" 2>/dev/null || true
# The starter is for the player's own group, not for all in the group render: it can give any program a higher priority.
if [ -n "$priority" ]; then
	player=${user:-$(id -nu "${PKEXEC_UID:-${SUDO_UID:-0}}")}
	refused=$(sh "$dir/kyty-gpu-right.sh" install "$(id -g "$player")" 2>&1) && { echo "$refused"; refused=; } # (it does not keep the helper from being set up)
fi
sed "s|@BIN@|$bin|g" "$dir/kyty-lodhw.service" > "$unit"
chmod 644 "$unit"
systemctl daemon-reload
# An update replaces the binary under a running helper: restart it, or the old one keeps serving.
systemctl enable kyty-lodhw.service
systemctl restart kyty-lodhw.service
systemctl --no-pager --lines=5 status kyty-lodhw.service || true
if [ -n "$user" ] && [ "$user" != root ]; then
	if id -nG "$user" | tr ' ' '\n' | grep -qx render; then
		echo "$user is in the group render already"
	else
		usermod -aG render "$user"
		echo "$user is now in the group render: log out and back in (or reboot) for it to apply"
	fi
fi
echo "kyty-lodhw installed: $bin/kyty-lodhw, $unit (socket /run/kyty-lodhw.sock, group render)"
# Only where the kernel has zswap's shrinker switch (zswap built in); without zswap nothing changes.
if [ -e "$zswap_param" ]; then
	printf '# KytyPS5-Native (--install-helper): zswap keeps compressed pages in RAM instead of writing them\n# to the swap device in the background. Remove with --install-helper --remove.\nw %s - - - - N\n' \
		"$zswap_param" > "$zswap_conf"
	chmod 644 "$zswap_conf"
	echo N > "$zswap_param" 2>/dev/null || true
	echo "zswap shrinker off: $zswap_conf (now and at every boot)"
fi
sh "$dir/kytylink-firewall.sh" open || true
[ -z "$refused" ] || echo "--gpu-priority: $refused"

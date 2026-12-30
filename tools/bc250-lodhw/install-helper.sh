#!/bin/sh
# Installs kyty-lodhw as a system service: sudo ./install-helper.sh (from the release folder).
# The socket /run/kyty-lodhw.sock belongs to the group of the user who ran sudo.
# It also opens KytyLink's port in the firewall for the home network (kytylink-firewall.sh beside it).
# --gpu-priority: also sets up kyty-gpu-right, for KYTY_PRESENT_QUEUE_HIGH=1; without it a starter that is there is left alone.
# Remove: sudo ./install-helper.sh --remove (the starter too)
set -eu
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
unit=/etc/systemd/system/kyty-lodhw.service
# SteamOS keeps /usr read-only and wipes it on updates: the helper goes under /var there
# (/var/usrlocal/bin where it exists, as on Bazzite).
bin=/usr/local/bin
if [ -d /var/usrlocal ]; then
	bin=/var/usrlocal/bin
elif command -v steamos-readonly >/dev/null; then
	bin=/var/lib/kyty-lodhw
fi
# Not for the Decky plugin (KYTY_HELPER_FILES), which runs this again with each new Kyty: there its switch for KytyLink opens and closes.
firewall() {
	[ -n "${KYTY_HELPER_FILES:-}" ] || sh "$(dirname "$(readlink -f "$0")")/kytylink-firewall.sh" "$1" || true
}
if [ "${1:-}" = "--remove" ]; then
	systemctl disable --now kyty-lodhw.service 2>/dev/null || true
	rm -f "$unit" "$bin/kyty-lodhw"
	[ ! -f "$(dirname "$(readlink -f "$0")")/kyty-gpu-right.sh" ] || sh "$(dirname "$(readlink -f "$0")")/kyty-gpu-right.sh" remove
	systemctl daemon-reload
	firewall close
	exit 0
fi
# kyty-lodhw and its unit from KYTY_HELPER_FILES (the Decky plugin runs its own copy of this script).
dir=${KYTY_HELPER_FILES:-$(dirname "$(readlink -f "$0")")}
install -Dm755 "$dir/kyty-lodhw" "$bin/kyty-lodhw"
# The starter with the right to a GPU queue of high priority: the one beside this script alone (kyty-gpu-right.sh).
right=$(dirname "$(readlink -f "$0")")/kyty-gpu-right.sh
refused=
if [ "${1:-}" = --gpu-priority ]; then
	refused=$(sh "$right" install "${SUDO_GID:-$(id -g "${PKEXEC_UID:-0}")}" 2>&1) && { echo "$refused"; refused=; } # (it does not keep the helper from being set up)
fi
sed "s|@GID@|${SUDO_GID:-$(id -g)}|; s|@BIN@|$bin|" "$dir/kyty-lodhw.service" > "$unit"
systemctl daemon-reload
# An update replaces the binary under a running helper: restart it, or the old one keeps serving until a reboot.
systemctl enable kyty-lodhw.service
systemctl restart kyty-lodhw.service
systemctl --no-pager --lines=0 status kyty-lodhw.service
firewall open
[ -z "$refused" ] || echo "--gpu-priority: $refused"

#!/bin/sh
# kyty-gpu-right.sh install <group> | remove, as root: sets up kyty-gpu-right, the starter that gives Kyty the right to a GPU queue of high priority (kyty-gpu-right.c),
# or takes it away. Run by install-helper.sh, and by the Decky plugin at its start: what is as it should be is left alone, so that an update of the system that dropped the
# capability, or a new version, is put right. Only the program beside this script is ever installed: the folder it comes from has to be root's (Decky's plugin folder, the
# AppImage), or what the player ran with sudo. Without setcap, or on a file system without capabilities, there is no starter: Kyty runs at normal priority then.
set -eu
name=kyty-gpu-right
here=$(dirname "$(readlink -f "$0")")
# As install-helper.sh has it: SteamOS keeps /usr read-only, Fedora Atomic has /usr/local as /var/usrlocal.
bin=${KYTY_GPU_RIGHT_BIN:-}
if [ -z "$bin" ]; then
	bin=/usr/local/bin
	if [ -d /var/usrlocal ]; then
		bin=/var/usrlocal/bin
	elif command -v steamos-readonly >/dev/null 2>&1 || [ ! -w /usr/local ]; then
		bin=/var/lib/kyty-lodhw
	fi
fi
to=$bin/$name
case ${1:-} in
install)
	group=${2:?the group that may run it}
	[ -f "$here/$name" ] || { echo "$name: the program is not beside $here/$name.sh: nothing installed"; exit 0; }
	if ! command -v setcap >/dev/null 2>&1 || ! command -v getcap >/dev/null 2>&1; then
		rm -f "$to"
		echo "$name: no setcap here: Kyty runs at normal GPU priority"
		exit 0
	fi
	gid=$(getent group "$group" | cut -d: -f3)
	[ "$gid" != 0 ] || { echo "$name: not for the group root: run this by sudo as the player"; exit 0; }
	[ -n "$gid" ] || { echo "$name: no group '$group'" >&2; exit 1; }
	if [ -f "$to" ] && [ ! -L "$to" ] && cmp -s "$here/$name" "$to" && [ "$(stat -c %u:%g:%a "$to")" = "0:$gid:750" ] && getcap "$to" | grep -q ' cap_sys_nice[=+]p$'; then
		exit 0
	fi
	# Made beside it and put in its place in one step: a Kyty that starts now has the old one or the new one.
	[ -d "$bin" ] || install -d -m755 "$bin"
	[ ! -d "$to" ] || { echo "$name: $to is a folder" >&2; exit 1; }
	new=$(mktemp "$bin/.$name.XXXXXX")
	trap 'rm -f "$new"' EXIT
	cat "$here/$name" > "$new"
	chown "0:$gid" "$new"
	chmod 750 "$new"
	# (Permitted, not effective: where the kernel withholds the capability, in a container, the program still starts and hands on nothing.)
	if ! setcap cap_sys_nice=p "$new" 2>/dev/null; then
		rm -f "$to"
		echo "$name: this file system takes no capabilities: Kyty runs at normal GPU priority"
		exit 0
	fi
	mv -fT "$new" "$to"
	trap - EXIT
	echo "$name installed: $to (group $group)"
	;;
remove)
	rm -f "$to" "/usr/local/bin/$name" "/var/usrlocal/bin/$name" "/var/lib/kyty-lodhw/$name" 2>/dev/null || true
	;;
*)
	echo "usage: $name.sh install <group> | remove" >&2
	exit 2
	;;
esac

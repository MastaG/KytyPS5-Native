#!/bin/sh
# kyty-gpu-right.sh install <group> [<file>] | check <group> | remove [<file>], as root: sets up kyty-gpu-right, the starter that gives Kyty the right to a GPU queue of high priority (kyty-gpu-right.c),
# or takes it away. Kyty is started by it with KYTY_PRESENT_QUEUE_HIGH=1 only (kytyps5-run.sh; kyty-gpu-right.c says when that helps and what it can cost). So it is
# installed on request alone: by install-helper.sh --gpu-priority, and by the Decky plugin when its row for the switch is turned on, and at the plugin's start while it is
# on: what is as it should be is left alone, so that an update of the system that dropped the capability, or a new version, is put right. Only the program beside this script
# is ever installed, and the script trusts the folder it lies in. Decky's plugin folder is root's; what the AppImage unpacks is the player's own, who runs it with sudo or
# pkexec: whoever can write there has the player's account already.
# Without setcap, on a file system without capabilities, or in a group that others are in too, there is no starter: Kyty runs at normal priority then. The script
# says why in one line and ends with 3, each time it is asked; other ends that are not 0 are errors. check: whether the one that is installed works, nothing is changed.
# <file>: the starter that the caller set up itself (the Decky plugin remembers its own). install takes it away when there may be none, and remove takes away that one alone.
# A starter of somebody else's stays when it is refused, and the script says so; remove without a file is for the whole helper and takes all of them.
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
# Whether a program really gets the right: a mount with nosuid or a container takes it away without a word. 2: there is no setpriv to look with.
works() {
	command -v setpriv >/dev/null 2>&1 || return 2
	has=$(setpriv --reuid 65534 --regid "$1" --clear-groups "$to" /bin/cat /proc/self/status 2>/dev/null | sed -n 's/^CapEff:[[:space:]]*//p')
	[ $((0x${has:-0} >> 23 & 1)) = 1 ]
}
useless="$name: installed as $to, but a program started by it does not get the right here: Kyty runs at normal GPU priority"
# refuse <why>: there may be no starter here.
refuse() {
	if [ ! -e "$to" ] || [ "${mine:-}" -ef "$to" ]; then
		rm -f "$to"
		echo "$name: $1: Kyty runs at normal GPU priority"
		exit 3
	fi
	looked=0
	works "$gid" || looked=$?
	case $looked in
	0) echo "$name: $1: not set up again, but the one that is there works and is left: $to" ;;
	2) echo "$name: $1: not set up again, but the one that is there is left: $to. There is no setpriv here: not checked whether it works" ;;
	*) echo "$name: $1, and the one that is there does not work and is left, $to: Kyty runs at normal GPU priority"; exit 3 ;;
	esac
	exit 0
}
case ${1:-} in
check)
	gid=$(getent group "${2:?the group that may run it}" | cut -d: -f3)
	[ -f "$to" ] || { echo "$name: not installed"; exit 3; }
	looked=0
	works "$gid" || looked=$?
	[ $looked != 1 ] || { echo "$useless"; exit 3; }
	;;
install)
	group=${2:?the group that may run it}
	mine=${3:-}
	[ -f "$here/$name" ] || { echo "$name: the program is not beside $here/$name.sh: nothing installed"; exit 3; }
	gid=$(getent group "$group" | cut -d: -f3)
	[ "$gid" != 0 ] || { echo "$name: not for the group root: run this by sudo as the player"; exit 3; }
	[ -n "$gid" ] || { echo "$name: no group '$group'" >&2; exit 1; }
	if ! command -v setcap >/dev/null 2>&1 || ! command -v getcap >/dev/null 2>&1; then refuse "no setcap here"; fi
	# It can give any program of the group's a higher priority: for the player alone. (Accounts whose own group it is, and those that are listed in it.)
	members=$({ getent passwd | cut -d: -f1,4 | sed -n "s/:$gid\$//p"; getent group "$group" | cut -d: -f4 | tr , '\n'; } | sed '/^$/d' | sort -u | wc -l)
	[ "$members" -le 1 ] || refuse "others are in the group $group too"
	if [ -f "$to" ] && [ ! -L "$to" ] && cmp -s "$here/$name" "$to" && [ "$(stat -c %u:%g:%a "$to")" = "0:$gid:750" ] && getcap "$to" | grep -q ' cap_sys_nice[=+]p$'; then
		looked=0
		works "$gid" || looked=$?
		[ $looked != 1 ] || { echo "$useless"; exit 3; }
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
	setcap cap_sys_nice=p "$new" 2>/dev/null || refuse "this file system takes no capabilities"
	mv -fT "$new" "$to"
	trap - EXIT
	looked=0
	works "$gid" || looked=$?
	case $looked in
	0) echo "$name installed: $to (group $group)" ;;
	2) echo "$name installed: $to (group $group). There is no setpriv here: not checked whether a program gets the right" ;;
	*) echo "$useless"; exit 3 ;;
	esac
	;;
remove)
	if [ -n "${2:-}" ]; then
		[ "${2##*/}" = "$name" ] || { echo "$name: not a starter: $2" >&2; exit 1; }
		set -- "$2"
	else
		set -- "$to" "/usr/local/bin/$name" "/var/usrlocal/bin/$name" "/var/lib/kyty-lodhw/$name"
	fi
	for f; do
		[ -e "$f" ] || [ -L "$f" ] || continue
		rm -f "$f" && echo "$name removed: $f" || true
	done
	;;
*)
	echo "usage: $name.sh install <group> [<file>] | check <group> | remove [<file>]" >&2
	exit 2
	;;
esac

#!/bin/sh
# kyty-gpu-right.sh install <group> | remove, as root: sets up kyty-gpu-right, the starter that gives Kyty the right to a GPU queue of high priority (kyty-gpu-right.c),
# or takes it away. Run by install-helper.sh, and by the Decky plugin at its start: what is as it should be is left alone, so that an update of the system that dropped the
# capability, or a new version, is put right. Only the program beside this script is ever installed, and the script trusts the folder it lies in. Decky's plugin folder is
# root's; what the AppImage unpacks is the player's own, who runs it with sudo or pkexec: whoever can write there has the player's account already.
# Without setcap, on a file system without capabilities, or in a group that others are in too, there is no starter: Kyty runs at normal priority then.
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
	# It can give any program of the group's a higher priority: for the player alone. (Accounts whose own group it is, and those that are listed in it.)
	members=$({ getent passwd | cut -d: -f1,4 | sed -n "s/:$gid\$//p"; getent group "$group" | cut -d: -f4 | tr , '\n'; } | sed '/^$/d' | sort -u | wc -l)
	if [ "$members" -gt 1 ]; then
		rm -f "$to"
		echo "$name: others are in the group $group too: Kyty runs at normal GPU priority"
		exit 0
	fi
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
	# Whether a program really gets it: a mount with nosuid or a container takes it away without a word.
	if ! command -v setpriv >/dev/null 2>&1; then
		echo "$name installed: $to (group $group). There is no setpriv here: not checked whether a program gets the right"
		exit 0
	fi
	has=$(setpriv --reuid 65534 --regid "$gid" --clear-groups "$to" /bin/cat /proc/self/status 2>/dev/null | sed -n 's/^CapEff:[[:space:]]*//p')
	if [ $((0x${has:-0} >> 23 & 1)) = 1 ]; then
		echo "$name installed: $to (group $group)"
	else
		echo "$name: installed as $to, but a program started by it does not get the right here: Kyty runs at normal GPU priority"
	fi
	;;
remove)
	rm -f "$to" "/usr/local/bin/$name" "/var/usrlocal/bin/$name" "/var/lib/kyty-lodhw/$name" 2>/dev/null || true
	;;
*)
	echo "usage: $name.sh install <group> | remove" >&2
	exit 2
	;;
esac

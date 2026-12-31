#!/bin/sh
# KytyLink's port in this machine's firewall: kytylink-firewall.sh open | close | status [port]
#
# open and close run as root. install-helper.sh, the Decky plugin's switch for KytyLink and the player call this; what is let in is
# written here and nowhere else: TCP 47800 (link/settings.h PORT), and UDP 5353 (multicast DNS, by which an app finds this machine) where
# the firewall does not let that in already. Only from addresses of a home network.
#
# It knows ufw and firewalld, and changes the one that is active. Without one it changes nothing. It never switches a firewall on or off.
# Its rules stay after a reboot, and close removes these alone, for whatever port:
#   ufw        have the comment KytyLink, and the form that is made here
#   firewalld  rules have no names, so it is their priority, 4780. They come after the zone's own: what the player forbids stays so
#
# status only reads. Exit status: 0 KytyLink is let in, or no firewall is active; 1 it is kept out; 3 it cannot be read, by
# somebody who is not root for one.
# open and close: 0 done, or nothing to do; 1 it failed, with one line on standard error.
set -uf
LC_ALL=C
export LC_ALL
V4='10.0.0.0/8 172.16.0.0/12 192.168.0.0/16'
V6='fe80::/10 fc00::/7'
PRIORITY=4780
etc=${KYTYLINK_FIREWALL_ETC:-} # another /etc, for tests: they have a PATH of their own as well
[ -n "$etc" ] || { etc=/etc PATH=$PATH:/usr/sbin:/sbin; export PATH; }
word=${1:-} port=${2:-47800}
case $word in
open | close | status) ;;
*) echo "Usage: $0 open | close | status [port]" >&2; exit 2 ;;
esac
case $port in
*[!0-9]* | ??????*) port=0 ;;
esac
[ "$port" -ge 1024 ] && [ "$port" -le 65535 ] || { echo "no port from 1024 to 65535: ${2:-}" >&2; exit 2; }
root=
[ "$(id -u)" = 0 ] && root=1
[ "$word" = status ] || [ -n "$root" ] || { echo "run as root" >&2; exit 1; }

failed() {
	echo "Firewall: $(printf '%s\n' "$1" | grep . | tail -n 1)" >&2
	[ "$word" = status ] && exit 3
	exit 1
}
# A command of the firewall's. Its output is in $said; when it fails, that is the end.
ask() {
	said=$("$@" 2>&1 </dev/null) || failed "${said:-$1 failed}"
}

# --- ufw -----------------------------------------------------------------------------------------------------------------

UFW_VERB='^ufw (allow|limit)( log| log-all)?'
UFW_OURS="^ufw allow from ($(echo "$V4 $V6" | tr ' ' '|')) to any port [0-9]+ proto (tcp|udp) comment 'KytyLink'\$"

# The rules that are needed. ufw's own rules let multicast DNS in, unless somebody took that out.
ufw_wanted() {
	ranges=$V4
	grep -qi '^IPV6=["'\'']*yes' "$etc/default/ufw" 2>/dev/null && ranges="$V4 $V6"
	for range in $ranges; do
		echo "from $range to any port $port proto tcp"
		case $range in
		*:*) own=$etc/ufw/before6.rules ;;
		*) own=$etc/ufw/before.rules ;;
		esac
		grep -Eq -e '^-A ufw6?-before-input .*--dport 5353 .*-j ACCEPT' "$own" 2>/dev/null || echo "from $range to any port 5353 proto udp"
	done
}

ufw_open() {
	ask ufw show added
	added=$said
	while read -r rule; do
		# ufw takes the same rule with another verb or comment for a change of the one that is there: the player's stays as it is
		there=$(printf '%s\n' "$added" | grep -Ex "ufw [a-z]+( log| log-all)? $rule( comment .*)?")
		case $there in
		'') ;;
		'ufw deny '* | 'ufw reject '*) failed "there is a rule against it: $there" ;;
		*) continue ;;
		esac
		# shellcheck disable=SC2086 # (words)
		ask ufw allow $rule comment KytyLink
	done <<-END
		$(ufw_wanted)
	END
}

ufw_close() {
	ask ufw show added
	added=$(printf '%s\n' "$said" | grep -E "$UFW_OURS")
	while read -r _ rule; do
		# shellcheck disable=SC2086
		[ -z "$rule" ] || ask ufw delete ${rule% comment *}
	done <<-END
		$added
	END
}

# What it keeps out, one a line
ufw_missing() {
	ask ufw status verbose
	case $said in *'Default: allow (incoming)'*) return ;; esac
	ask ufw show added
	added=$said
	ufw_wanted | while read -r rule; do
		proto=${rule##* } number=${rule#*port }
		number=${number%% *}
		printf '%s\n' "$added" | grep -Eq "$UFW_VERB ($rule|$number(/$proto)?)( comment .*)?\$" || echo "$proto $number"
	done
}

# --- firewalld -----------------------------------------------------------------------------------------------------------

FWD_OURS="rule priority=\"$PRIORITY\" family=\"ipv[46]\" source address=\"[0-9a-f.:/]+\" port port=\"[0-9]+\" protocol=\"(tcp|udp)\" accept"

# The zones of the network cards where Kyty listens (link/homeAddress.cpp): with an address of a home network and no tunnel, those that
# lead out of the house before others. A card without a zone, or no card at all now: the default zone.
fwd_zones() {
	tunnels=$(ip -o link show up | awk '/[<,]POINTOPOINT[,>]/ { sub(/[@:].*/, "", $2); print $2 }')
	cards=$(ip -o address show up | awk '
		$3 == "inet" && $4 ~ /^(10\.|192\.168\.|172\.(1[6-9]|2[0-9]|3[01])\.)/ || $3 == "inet6" && $4 ~ /^(f[cd]|fe[89ab])/ { print $2 }' | sort -u)
	[ -z "$tunnels" ] || cards=$(printf '%s\n' "$cards" | grep -vxF -e "$tunnels")
	leads=$( (ip -4 route show default; ip -6 route show default) 2>/dev/null | awk '{ for (i = 1; i < NF; i++) if ($i == "dev") print $(i + 1) }')
	first=$([ -z "$leads" ] || printf '%s\n' "$cards" | grep -xF -e "$leads")
	ask firewall-cmd --get-default-zone
	default=$said
	for card in ${first:-${cards:-none}}; do
		if zone=$(firewall-cmd --get-zone-of-interface="$card" 2>/dev/null); then echo "$zone"; else echo "$default"; fi
	done | sort -u
}

# zone<Tab>rule of all that are ours. $1: "" what counts now, --permanent what counts after a reboot
fwd_ours() {
	# shellcheck disable=SC2086 # (nothing, or one word)
	ask firewall-cmd $1 --list-all-zones
	printf '%s\n' "$said" | awk '/^[^ \t]/ { zone = $1 } /^[ \t]+rule / { sub(/^[ \t]+/, ""); print zone "\t" $0 }' | grep -Ex "[^	]+	$FWD_OURS" || :
}

fwd_wanted() { # "" or --permanent, zone
	ranges=$V4
	[ -e /proc/net/if_inet6 ] && ranges="$V4 $V6"
	# shellcheck disable=SC2086
	mdns=$(firewall-cmd $1 --zone="$2" --query-service=mdns 2>/dev/null)
	for range in $ranges; do
		case $range in
		*:*) family=ipv6 ;;
		*) family=ipv4 ;;
		esac
		rule="rule priority=\"$PRIORITY\" family=\"$family\" source address=\"$range\" port"
		echo "$rule port=\"$port\" protocol=\"tcp\" accept"
		[ "$mdns" = yes ] || echo "$rule port=\"5353\" protocol=\"udp\" accept"
	done
}

# Adds to or removes from a zone the rules of standard input, all by one call, for each takes a while.
fwd_change() { # "" or --permanent, zone, add or remove
	mode=$1 zone=$2 verb=$3
	set --
	while read -r rule; do
		[ -z "$rule" ] || set -- "$@" "--$verb-rich-rule=$rule"
	done
	[ $# != 0 ] || return 0
	# shellcheck disable=SC2086
	ask firewall-cmd $mode --zone="$zone" "$@"
	# (of several it says which one failed, and that all went well)
	case $said in *Warning:*) failed "$(printf '%s\n' "$said" | grep Warning:)" ;; esac
}

# Both what counts now and what counts after a reboot, for --reload would drop what somebody else set only for now.
fwd_open() {
	zones=$(fwd_zones)
	[ -n "$zones" ] || exit 1 # (it has said why)
	for mode in "" --permanent; do
		ours=$(fwd_ours "$mode") || exit 1
		for zone in $zones; do
			have=$(printf '%s\n' "$ours" | awk -F '\t' -v zone="$zone" '$1 == zone { print $2 }')
			fwd_change "$mode" "$zone" add <<-END
				$(fwd_wanted "$mode" "$zone" | grep -vxF -e "${have:-none}")
			END
		done
	done
}

fwd_close() {
	for mode in "" --permanent; do
		ours=$(fwd_ours "$mode") || exit 1
		for zone in $(printf '%s\n' "$ours" | cut -f 1 | sort -u); do
			fwd_change "$mode" "$zone" remove <<-END
				$(printf '%s\n' "$ours" | awk -F '\t' -v zone="$zone" '$1 == zone { print $2 }')
			END
		done
	done
}

fwd_missing() {
	ours=$(fwd_ours "") || exit 1
	ask firewall-cmd --list-all-zones
	targets=$(printf '%s\n' "$said" | awk '/^[^ \t]/ { zone = $1 } $1 == "target:" { print zone, $2 }')
	for zone in $(fwd_zones); do
		printf '%s\n' "$targets" | grep -qxF "$zone ACCEPT" && continue
		fwd_wanted "" "$zone" | while read -r rule; do
			printf '%s\n' "$ours" | grep -qxF "$zone	$rule" && continue
			proto=${rule#*protocol=\"} number=${rule#*port port=\"}
			proto=${proto%%\"*} number=${number%%\"*}
			firewall-cmd --zone="$zone" --query-port="$number/$proto" >/dev/null 2>&1 || echo "$proto $number"
		done
	done
}

# Whether the player may read firewalld's rules without being asked for a password
fwd_readable() {
	[ -n "$root" ] && return
	for action in info config.info; do
		pkcheck --action-id "org.fedoraproject.FirewallD1.$action" --process $$ >/dev/null 2>&1 || return
	done
}

# --- SteamOS ---------------------------------------------------------------------------------------------------------------

# An update of SteamOS keeps of /etc only what is on its list, to which this folder adds. (Elsewhere, Fedora Atomic too, /etc stays.)
keep=$etc/atomic-update.conf.d/kytylink-firewall.conf
keep_files() {
	[ -d "$etc/atomic-update.conf.d" ] || return 0
	{
		echo "# KytyLink's rules in the firewall stay after an update of SteamOS (kytylink-firewall.sh; close removes this file)"
		[ -z "$ufw" ] || printf '%s\n' /etc/ufw/user.rules /etc/ufw/user6.rules
		[ -z "$fwd" ] || for zone in $zones; do echo "/etc/firewalld/zones/$zone.xml"; done
	} >"$keep" || failed "$keep not written"
}

# --- open, close, status ---------------------------------------------------------------------------------------------------

ufw='' fwd='' zones=''
if command -v ufw >/dev/null; then
	if [ -n "$root" ]; then
		ask ufw status
		case $said in *'Status: active'*) ufw=1 ;; esac
	elif grep -qsi '^ENABLED=yes' "$etc/ufw/ufw.conf"; then
		ufw=1
	fi
fi
command -v firewall-cmd >/dev/null && systemctl is-active --quiet firewalld.service && fwd=1
names="${ufw:+ufw}${ufw:+${fwd:+ and }}${fwd:+firewalld}"
if [ -z "$names" ]; then
	echo "no active firewall (ufw, firewalld)$([ "$word" = status ] || echo ': nothing changed')"
	exit 0
fi

case $word in
open)
	[ -z "$ufw" ] || ufw_open
	[ -z "$fwd" ] || fwd_open
	keep_files
	echo "$names: KytyLink is let in (TCP $port)"
	;;
close)
	[ -z "$ufw" ] || ufw_close
	[ -z "$fwd" ] || fwd_close
	rm -f "$keep"
	echo "$names: KytyLink's rules removed"
	;;
status)
	if [ -z "$root" ] && { [ -n "$ufw" ] || ! fwd_readable; }; then
		echo "$names: only root can read whether KytyLink is let in (TCP $port)"
		exit 3
	fi
	missing=
	if [ -n "$ufw" ]; then missing=$(ufw_missing) || exit 3; fi
	if [ -n "$fwd" ]; then missing="$missing $(fwd_missing)" || exit 3; fi
	missing=$(printf '%s\n' "$missing" | grep -Eo '(tcp|udp) [0-9]+' | sort -u | tr '[:lower:]\n' '[:upper:],' | sed 's/,$//; s/,/ and /')
	if [ -n "$missing" ]; then
		echo "$names: KytyLink is not let in ($missing)"
		exit 1
	fi
	echo "$names: KytyLink is let in (TCP $port)"
	;;
esac

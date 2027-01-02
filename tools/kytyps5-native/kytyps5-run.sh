#!/bin/bash
# Plays a PS5 game in KytyPS5-Native from a Steam shortcut (the Decky plugin adds them).
# Usage (Steam launch options): kytyps5-run.sh "<game folder or .zar>" [--keep-steam] [--console-language=<0-29>]
#                                [--addcont-dir=<folder>]
#        (the launcher's Run): kytyps5-run.sh "<game>" --launcher -- <the emulator's arguments, --game included>
#        (gamescope-session-plus): kytyps5-run.sh --install-session-wrapper | --remove-session-wrapper
#        (KytyLink without the Decky plugin): kytyps5-run.sh --kytylink on | off
#
# --launcher: started from the launcher window. The game gets what a Steam shortcut gives it (the title defaults, the
# env file, the in-game menu's last choices, the patch file, HLX's setup) with the launcher's own settings (screen,
# present mode, add-ons, cheats) as the launcher passes them; Steam, Decky and the videos are left alone, and the game
# runs from the launcher's folder, where its saves are. Without it the launcher ran the emulator directly and the game
# started without any of the former.
#
# By default Steam is unloaded while the game runs: Steam and its web helpers hold 2-3 GB of RAM that a
# big PS5 game needs (Gran Turismo 7 uses ~12.6 of 14.8 GB). It comes back on any exit. --keep-steam
# leaves Steam running (enough for smaller games; its overlay and menu stay).
# With Steam unloaded, Decky's service is stopped too and started again when the game is left: kytyps5-decky.py.
# Without the right to stop it, its plugins but KytyPS5-Native are turned off. ~/.config/KytyPS5-Native/keep-plugins
# lists plugin names to leave on (one a line; * leaves them all on; KytyPS5-Native keeps the service).
# ~/.config/KytyPS5-Native/boot.webm plays before the game and exit.webm when the game is left from the
# in-game menu (PS button). A missing file plays nothing. Games run in HDR when gamescope outputs it;
# ~/.config/KytyPS5-Native/sdr (the plugin's HDR toggle turned off) keeps them in SDR.
# ~/.config/KytyPS5-Native/addcont/<title id> lists the game's add-ons (DLC and licences), a line each:
# <label> or <label>=<folder with its data>; a # starts a comment. A game can wait for one of them
# forever (Ghost of Yotei stays on a black loading screen without its two).
# <game folder>/addcont: a folder of add-on packages (each with its sce_sys/param.json), passed as
# --addcont-dir, the way the launcher's add-ons folder setting does. A .zar cannot hold one the emulator
# sees: the addcont folder of a folder named as the .zar without .zar (or .lz4.zar), beside it, is passed
# the same way (PPSA26344-app0/addcont next to PPSA26344-app0.lz4.zar), whoever made the shortcut;
# --addcont-dir=<folder> names any other (kytyps5-steam-sync writes it for the folder beside the .zar too).
# ~/.config/KytyPS5-Native/present-mode/<title id> holds the game's present mode while it is not Kyty's
# default (Mailbox): the word Fifo or Immediate on its first line. The plugin's game page writes it.
# ~/.config/KytyPS5-Native/vblank/<title id> and ~/.config/KytyPS5-Native/vblank-default hold the refresh
# rate Kyty gives the game, in Hz (--vblank-frequency, 30 to 360; without a file Kyty follows the display: 120 on
# a display of 119 Hz or more, else 60; a title gets 120 only when it asks for that output mode). The game's file wins
# over the global one. The plugin writes them.
# ~/.config/KytyPS5-Native/audio/<title id> and ~/.config/KytyPS5-Native/audio-default hold the audio
# output's channels (KYTY_AUDIO_CHANNELS): 2, 6 or 8, or auto for what the device reports. The game's
# file wins over the global one. The plugin writes them.
# ~/.config/KytyPS5-Native/language/<title id> and ~/.config/KytyPS5-Native/language-default hold the console
# language a game runs in, as its code (ja-JP, en-US, ... uk-UA: Kyty's console languages). The game's file wins over
# the global one, and both over Steam's language (--console-language in the shortcut). The plugin writes them.
# ~/.config/KytyPS5-Native/hdr/<title id> holds on or off: the game's HDR, over the plugin's switch for all
# games ($CONFIG/sdr). The plugin's game page writes it.
# ~/.config/KytyPS5-Native/steam-frame-limit holds the frame limit that is set in Steam, in frames a second, 0 for none
# (without the file it is not known, or not switched on). The plugin writes it, from Steam's own settings. A game that runs
# without Steam gets it (steam_frame_limit below).
# ~/.config/KytyPS5-Native/kytylink holds network or nothing: KytyLink, by which another device in the home network shows a
# game and plays it, for the whole system (KYTY_KYTYLINK=1 for every game; a KYTY_KYTYLINK of the env file stays). No file:
# off. The plugin's side panel writes it, or --kytylink, by kytyps5-link.py beside this script, which also brings KytyLink's service and its
# list of games. The plugin keeps that list up to date; without it --kytylink on is said again when there are other games. "on" is a plugin's of before, and meant the link to the headset app at 127.0.0.1
# alone. It opens no port in the home network that nobody has agreed to: it counts as off.
# ~/.config/KytyPS5-Native/vr/<title id> holds automatic or off (on: automatic, as it was called before): with automatic
# the game finds a headset when one comes (--vr), wherever it comes from; KytyLink is one way of several. No file: automatic for
# a game that supports VR, which Kyty finds out (--vr-auto). The plugin's game page and the Home menu ("VR headset") write it.
# ~/.config/KytyPS5-Native/user-name holds the PS5 user name games see (its first line, 1 to 16 bytes); without it,
# ~/.config/KytyPS5-Native/user-name-steam (an empty file) takes the Steam name of the account last signed in.
# Neither: Kyty's own name, "Kyty". The plugin's "PS5 user name" row writes them.
# Saves: ~/.local/share/KytyPS5-Native/data. Log: ~/.local/share/KytyPS5-Native/logs/<title id>.log
# Restart game (the in-game Home menu): Kyty exits with RESTART_STATUS (given to it as KYTY_RESTART_EXIT_CODE; without
# that variable the menu has no Restart row) and this script execs itself again, in the same process (same PID, process
# group, systemd unit and lock), with the arguments and environment it was started with: the env file, the menu file
# and the title defaults are read anew, so the menu's (next start) choices apply. The Steam unload and the boot video
# are not done again. More than 3 restarts in 60 s: the game is not started again (a loop guard), the log says why.
# KytyLink's service (kyty_emulator --link-service) starts games by this script, too, and learns from it what goes on: .running-title beside the lock and
# data/.ended-<title id> in the share, kytyps5-next-start, kytyps5-steam-back and kytyps5-stopped in the user's runtime folder. What is in them: src/link_service/titleRun.h.
set -u
RESTART_STATUS=75
START_DIR=$PWD
mapfile -d '' START_ENV < <(env -0) # the environment as started, for a restart
HERE=$(cd "$(dirname "$0")" && pwd)
EMU=$HERE/kyty_emulator

SESSION_DIR=${XDG_CONFIG_HOME:-$HOME/.config}/gamescope-session-plus/sessions.d
WRAPPER=$HERE/kytyps5-session.sh
session_client() {
	local clients
	clients=$(systemctl --user list-units --state=active --no-legend --plain --full 'gamescope-session-plus@*.service' 2>/dev/null |
		sed -n 's/^[[:space:]]*gamescope-session-plus@\([a-zA-Z0-9_-][a-zA-Z0-9_.-]*\)\.service[[:space:]].*/\1/p')
	# With more than one session we cannot tell which display the shortcut belongs to.
	[ -n "$clients" ] && [[ $clients != *$'\n'* ]] && echo "$clients"
}
# Ours by its marker line, not by its bytes: an override from an older KytyPS5-Native still counts
# as installed, and --install-session-wrapper replaces it with the current one.
WRAPPER_MARK='# KytyPS5-Native session wrapper: remove with kytyps5-run.sh --remove-session-wrapper'
wrapper_installed() {
	[ -f "$SESSION_DIR/$1" ] && [ ! -L "$SESSION_DIR/$1" ] && grep -qxF "$WRAPPER_MARK" "$SESSION_DIR/$1"
}
case ${1:-} in
--install-session-wrapper | --remove-session-wrapper)
	client=$(session_client) || { echo "Run $1 with one gamescope-session-plus session active." >&2; exit 1; }
	if [ "$1" = --install-session-wrapper ] && [ ! -f "$WRAPPER" ]; then
		echo "$WRAPPER is missing. It ships next to kytyps5-run.sh: reinstall KytyPS5-Native." >&2
		exit 1
	fi
	file=$SESSION_DIR/$client
	ours=0
	if [ -e "$file" ] || [ -L "$file" ]; then
		wrapper_installed "$client" || { echo "Leaving $file alone. It is not a KytyPS5-Native wrapper." >&2; exit 1; }
		ours=1
	fi
	if [ "$1" = --remove-session-wrapper ]; then
		if [ "$ours" = 0 ]; then
			echo "No KytyPS5-Native session wrapper is installed for $client."
			exit 0
		fi
		rm -- "$file" || exit 1
	elif ! cmp -s "$WRAPPER" "$file"; then
		# Publish the complete override. A new one must not replace a file created while we were
		# copying it; an update replaces only our own.
		mkdir -p "$SESSION_DIR" || exit 1
		tmp=$(mktemp "$SESSION_DIR/.kytyps5.XXXXXX") || exit 1
		trap 'rm -f "$tmp"' EXIT
		cp "$WRAPPER" "$tmp" || exit 1
		if [ "$ours" = 1 ]; then
			wrapper_installed "$client" && mv -f -- "$tmp" "$file" || exit 1
		else
			ln -T "$tmp" "$file" || exit 1
		fi
	fi
	echo "$1 for $client done. Log out of Gaming Mode and back in for the change to take effect."
	exit 0
	;;
esac

if [ "${1:-}" = --kytylink ]; then
	case ${2:-} in
	on) # Whether a game supports VR takes some seconds for each: that is looked for afterwards, in a unit of its own.
		python3 "$HERE/kytyps5-link.py" on --no-look || exit
		firewall=$HERE/kytylink-firewall.sh
		if [ -f "$firewall" ] && ! said=$(sh "$firewall" status 2>&1); then
			echo "$said. To open it: sudo sh ${firewall@Q} open"
		fi
		systemd-run --user --collect --quiet python3 "$HERE/kytyps5-link.py" list ;;
	off) exec python3 "$HERE/kytyps5-link.py" off ;;
	*) echo "Usage: $0 --kytylink on | off" >&2; exit 2 ;;
	esac
	exit
fi

GAME=${1:?game folder}
GAME_OPTIONS=("${@:2}") # (as started, for the report of a crash: end_details)
KEEP_STEAM=0
LAUNCHER=0
LAUNCHER_ARGS=()
LANGUAGE_ARGS=
ADDCONT_DIRS=()
rest=0
for arg in "${@:2}"; do
	if [ "$rest" = 1 ]; then
		LAUNCHER_ARGS+=("$arg")
		continue
	fi
	case $arg in
	--keep-steam) KEEP_STEAM=1 ;;
	--launcher) LAUNCHER=1 KEEP_STEAM=1 ;;
	--) [ "$LAUNCHER" = 1 ] && rest=1 ;;
	--addcont-dir=*) ADDCONT_DIRS+=("${arg#*=}") ;;
	--console-language=*) LANGUAGE_ARGS="--console-language ${arg#*=}" ;;
	esac
done
# A shortcut to a .zar whose game was unpacked into a folder of the same name (the .zar removed since): the folder.
# Without this the title would be the .zar's name and nothing of the game's own (log, patches, env) would be found.
if [ ! -e "$GAME" ] && [ "${GAME%.zar}" != "$GAME" ] && [ -d "${GAME%.zar}" ]; then
	GAME=${GAME%.zar}
fi
# The title id (the log and the unit are named by it): from the game's param.json, inside the archive for
# a .zar, else the folder name.
if [ -f "$GAME" ]; then
	PARAM=$("$EMU" --zar-cat "$GAME" sce_sys/param.json 2>/dev/null)
else
	PARAM=$(cat "$GAME/sce_sys/param.json" 2>/dev/null)
fi
TITLE=$(printf '%s' "$PARAM" | grep -o '"titleId" *: *"[^"]*"' | head -1 | sed 's/.*"\([^"]*\)"$/\1/')
TITLE=${TITLE:-$(basename "$GAME" .zar)}
CONFIG=${XDG_CONFIG_HOME:-$HOME/.config}/KytyPS5-Native
SHARE=${XDG_DATA_HOME:-$HOME/.local/share}/KytyPS5-Native
mkdir -p "$SHARE/data" "$SHARE/logs"
LOG=$SHARE/logs/$TITLE.log
# A crash: what lay in the memory its registers point to. Beside the log and not in it, for it is the game's data and logs are passed on.
# The last five are kept. KYTY_CRASH_MEMORY=0 (env file): none.
export KYTY_CRASH_MEMORY_FILE=$SHARE/logs/crash-memory-$TITLE-$(date +%Y%m%d-%H%M%S).txt
n=0
for f in $(ls -t "$SHARE/logs" 2>/dev/null | grep -E '^crash-memory-[A-Za-z0-9_-]+\.txt$'); do
	n=$((n + 1))
	[ $n -lt 5 ] || rm -f "$SHARE/logs/$f"
done
RUNTIME=${XDG_RUNTIME_DIR:-/run/user/$(id -u)}
NEXT=$RUNTIME/kytyps5-next-start
RUN_SHELL= RUN_LINK= EMU_STATUS= WATCH= LEFT=0
# Beside the lock: which game this is, by which process and unit, and whether it runs or has ended and is still being put away.
running_is() { # <runs | ended>
	local fields unit
	fields=$(cat /proc/$$/stat 2>/dev/null)
	read -r -a fields <<< "${fields##*) }" # (from the third on: the 22nd is when it began)
	unit=$(sed -n 's|.*/\(kytyps5-[^/]*\)\.service$|\1|p' /proc/self/cgroup 2>/dev/null | head -1)
	printf 'title=%s\npid=%s\nbegan=%s\nunit=%s\nshell=%s\nlink=%s\nstate=%s\n' "$TITLE" "$$" "${fields[19]:-0}" "$unit" "$RUN_SHELL" "$RUN_LINK" "$1" > "$SHARE/.running-title.new" &&
		mv "$SHARE/.running-title.new" "$SHARE/.running-title"
}
ended_by() { # <status> <quit | stopped | crashed | memory | not-started | unknown> [a few words for the player]
	printf 'status=%s\nwhy=%s\ntext=%s\n' "$1" "$2" "${3:-}" > "$SHARE/data/.ended-$TITLE.new" && mv "$SHARE/data/.ended-$TITLE.new" "$SHARE/data/.ended-$TITLE" && HAS_SAID=1
}
HAS_SAID=
# The player has left from the menu, now that the emulator is gone: the exit video's watcher has seen it, or it is still to be seen. (Without the mark no video plays, and the watcher
# goes at once.)
has_left() { [ -e "$MARKER" ] || { [ -n "$WATCH" ] && { wait "$WATCH"; [ $? = 10 ]; }; }; }
# Also one that this shell has not heard of yet (Z): when both come in one moment, bash runs the trap first.
has_ended() { ! kill -0 "$1" 2>/dev/null || [[ $(cat "/proc/$1/stat" 2>/dev/null) = *') Z '* ]]; } # <process of this shell>
# This script is told to end (its unit is stopped, or a test ends its run), mostly with the game. How that has ended before stays said, and is
# said now when the game has crashed since this script looked last.
# A game that asked for a fixed refresh rate had the screen leave VRR (KYTY_VRR_PEG_DISPLAY), which leaves Kyty's mark behind the 0 of gamescope's property
# (HELD_MARK, src/graphics/presentation/vrr.h). The emulator puts VRR back as it ends; after a crash it is done here. Without the mark the property is somebody
# else's. Nothing is done while the emulator is still there.
vrr_back() {
	local i
	for i in {1..30}; do
		[ -n "$RUN_SHELL" ] && ! has_ended "$RUN_SHELL" || break
		[ "$i" -lt 30 ] || return 0
		sleep 0.1
	done
	[[ $(DISPLAY=$ROOT_DISPLAY timeout 5 xprop -root GAMESCOPE_VRR_ENABLED 2>/dev/null) = *' = 0, 1266242642' ]] || return 0
	if DISPLAY=$ROOT_DISPLAY timeout 5 xprop -root -f GAMESCOPE_VRR_ENABLED 32c -set GAMESCOPE_VRR_ENABLED 1 2>/dev/null; then
		echo "== $(date) VRR is on again: the game ended at a fixed refresh rate" >> "$LOG"
	else
		echo "== $(date) VRR could not be switched on again after the game's fixed refresh rate" >> "$LOG"
	fi
}
# A title in SDR takes the screen out of HDR, as on a console set to "HDR: on when supported" (KYTY_SDR_OUTPUT=0, in the env file or env-default: not). Kyty makes
# $SDR_SHOWN once it knows that the title shows SDR; gamescope's hdr_content_driven is switched on then, by which the screen is in HDR only while a window shows
# HDR, and off again when the game has ended. gamescope does not tell what it was before (asked without a value it switches it off), so that is its own default:
# who has it on for good sets KYTY_SDR_OUTPUT=0.
SDR_SHOWN=$RUNTIME/kytyps5-sdr-shown
SDR_HELD=$RUNTIME/kytyps5-sdr-held # the setting is on by this script; kept after a script that was ended before it could take it back
content_driven() { # <1 | 0>
	GAMESCOPE_WAYLAND_DISPLAY=${GAMESCOPE_WAYLAND_DISPLAY:-$(sed -n 's/^GAMESCOPE_WAYLAND_DISPLAY=//p' "$RUNTIME/gamescope-environment" 2>/dev/null)} \
		XDG_RUNTIME_DIR=$RUNTIME timeout 5 gamescopectl hdr_content_driven "$1" < /dev/null > /dev/null 2>&1
}
sdr_shown() {
	rm -f "$SDR_SHOWN"
	: > "$SDR_HELD"
	if content_driven 1; then
		: > "$SDR_HELD"
		has_ended "$EMUPID" && { hdr_back; return; } # (the game ended meanwhile, and with it maybe the one who takes it back)
		echo "== $(date) the game shows SDR: the screen leaves HDR for it (gamescope's hdr_content_driven)" >> "$LOG"
	else
		rm -f "$SDR_HELD"
		echo "== $(date) the game shows SDR, but gamescope could not be asked to leave HDR for it" >> "$LOG"
	fi
}
hdr_back() {
	rm -f "$SDR_SHOWN"
	[ -e "$SDR_HELD" ] || return 0
	if content_driven 0; then
		rm -f "$SDR_HELD"
		echo "== $(date) the screen is in HDR again" >> "$LOG"
	else
		echo "== $(date) gamescope could not be asked for HDR again after a game in SDR" >> "$LOG"
	fi
}
stopped() {
	[ -z "$HAS_SAID" ] || return
	if [ -n "$RUN_SHELL" ] && has_ended "$RUN_SHELL"; then
		[ -n "$EMU_STATUS" ] || { wait "$RUN_SHELL"; EMU_STATUS=$?; }
		has_left && LEFT=1
		case $LEFT$EMU_STATUS in
		?"$RESTART_STATUS" | 0129 | 0130 | 0143) ;; # (it may have been told the same, a moment before)
		*)
			end_reason "$EMU_STATUS" "$LEFT"
			say_ended "$EMU_STATUS" "$LEFT"
			return ;;
		esac
	fi
	ended_by 143 stopped
}
# The set-up of HLX DLSS that runs before this start (helix_dlss_first_start) ends with the script, and puts away what is half made.
SETUP_JOB=
stop_setup() {
	[ -n "$SETUP_JOB" ] || return 0
	kill "$SETUP_JOB" 2>/dev/null
	wait "$SETUP_JOB" 2>/dev/null
	SETUP_JOB=
}
# What KytyLink's service says of the next start: next_id and next_word. Whether that was not longer ago than so many seconds.
next_says() { # <seconds>
	local at
	next_id='' next_word=''
	[ -f "$NEXT" ] && read -r next_id next_word at < "$NEXT" && [[ $at =~ ^[0-9]+$ ]] && [ $((EPOCHSECONDS - at)) -lt "$1" ]
}
# KytyLink's service has ended this game from outside: no emulator is to come any more.
is_unwanted() { [ "$(cat "$RUNTIME/kytyps5-stopped" 2>/dev/null)" = "$TITLE" ]; }
# It was for one start of this game.
next_is_over() {
	[ "$next_id" != "$TITLE" ] || rm -f "$NEXT"
}
ADDCONT_ARGS=()
if [ -f "$CONFIG/addcont/$TITLE" ]; then
	while IFS= read -r line || [ -n "$line" ]; do
		line=$(printf '%s' "${line%%#*}" | sed 's/^[[:space:]]*//; s/[[:space:]]*$//')
		[ -n "$line" ] && ADDCONT_ARGS+=(--addcont "$line")
	done < "$CONFIG/addcont/$TITLE"
fi
[ -d "$GAME/addcont" ] && ADDCONT_ARGS+=(--addcont-dir "$GAME/addcont")
if [ -f "$GAME" ] && [ "${GAME%.zar}" != "$GAME" ]; then
	stem=${GAME%.zar}
	stem=${stem%.lz4}
	[ -d "$stem/addcont" ] && ADDCONT_DIRS=("$stem/addcont" "${ADDCONT_DIRS[@]}")
fi
declare -A addcont_seen=()
for dir in "${ADDCONT_DIRS[@]}"; do
	key=$(realpath -m "$dir")
	[ -d "$dir" ] && [ -z "${addcont_seen[$key]:-}" ] && ADDCONT_ARGS+=(--addcont-dir "$dir")
	addcont_seen[$key]=1
done
# The game's patch files, all given to Kyty in this order; a patch that needs a place of an earlier file's is left out, and the menu says so.
PATCH_ARGS=()
# 1. The PS Patch System file that comes with Kyty (patches/ next to this script, or /usr/share/kytyps5-native/patches from the package) and names the
# title id: copied to $CONFIG/patches/kyty/<title id>.xml, since the menu and the Decky plugin keep beside it which of its patches are on
# (<title id>.xml.enabled). A shipped .enabled names those that are on from the start (a title that does not start without one); it is copied only
# while there is none: the menu writes one at the first change, also when it turns the last patch off.
# Until 2026-12-31 the copy was $CONFIG/patches/<title id>.xml, now the player's own file alone; .<title id>.xml.shipped has the checksum of such a copy,
# and marks it also where a deploy has put a newer one there: the shipped file, or one before it that the deploy kept beside it (<file>.pre-*). What was on is taken over, and nothing is removed before its successor is in place.
kytys=$CONFIG/patches/kyty/$TITLE.xml
old=$CONFIG/patches/$TITLE.xml
stamp=$CONFIG/patches/.$TITLE.xml.shipped
shipped=
for f in "$HERE"/patches/*.xml /usr/share/kytyps5-native/patches/*.xml; do
	[ -f "$f" ] && grep -q "<ID>$TITLE</ID>" "$f" && { shipped=$f; break; }
done
put() { cp "$1" "$2.new" && cmp -s "$1" "$2.new" && mv "$2.new" "$2" || { rm -f "$2.new"; return 1; }; } # whole or not at all
[ -z "$shipped" ] && [ ! -f "$stamp" ] || mkdir -p "$CONFIG/patches/kyty"
kytys_copy() { # whether $old is one of Kyty's
	local f
	[ "$(sha256sum < "$old" | cut -d' ' -f1)" != "$(cat "$stamp")" ] || return 0
	[ -n "$shipped" ] || return 1
	for f in "$shipped" "$shipped".pre-*; do cmp -s "$old" "$f" && return 0; done
	return 1
}
if [ -f "$stamp" ]; then
	if [ ! -f "$old" ] || kytys_copy; then
		{ [ ! -f "$old" ] || [ -f "$kytys" ] || put "$old" "$kytys"; } &&
			{ [ ! -f "$old.enabled" ] || [ -f "$kytys.enabled" ] || put "$old.enabled" "$kytys.enabled"; } &&
			rm -f "$old" "$old.enabled" "$stamp"
	else
		rm -f "$stamp" # changed by the player: it is theirs
	fi
fi
if [ -n "$shipped" ]; then
	cmp -s "$shipped" "$kytys" || put "$shipped" "$kytys"
	# (not while what was on is still to be taken over: the next start would find these and drop it)
	[ ! -f "$shipped.enabled" ] || [ -e "$kytys.enabled" ] || [ -f "$stamp" ] || put "$shipped.enabled" "$kytys.enabled"
fi
[ -f "$kytys" ] && PATCH_ARGS+=(--game-patch "$kytys")
KYTYS_PATCH=("${PATCH_ARGS[@]}")
# 2. The collection's patches switched on in the Decky plugin. Kyty stops a game given patches for another version of
# it (the game was updated since): then they are left out.
PATCH=$CONFIG/patches/$TITLE.json
PATCH_OTHER= # that file when it is left out, for the log
if [ -f "$PATCH" ]; then
	version_of() { grep -o "\"$1\" *: *\"[^\"]*\"" | head -1 | sed 's/.*"\([^"]*\)"$/\1/'; }
	game_version=$(printf '%s' "$PARAM" | version_of contentVersion)
	patch_version=$(version_of version < "$PATCH")
	if [ -n "$patch_version" ] && [ "$patch_version" = "$game_version" ]; then PATCH_ARGS+=(--game-patch "$PATCH"); else PATCH_OTHER=$PATCH; fi
fi
# 3. A PS Patch System XML file of the player's own, as downloaded; the patches that are on are the names in $TITLE.xml.enabled.
# Kyty leaves out patches for another version of the game itself (patches by pattern work on any version). One that Kyty comes
# with too, by its name, is this file's.
[ -f "$old" ] && PATCH_ARGS+=(--game-patch "$old")
takes_several() { grep -qaF "More than once: applied in this order" "$EMU"; }
PATCH_ONE= # the one file that an emulator from before 2026-12-31 gets, which refuses a second: as then, the collection's, else the player's, else Kyty's
if [ ${#PATCH_ARGS[@]} -gt 2 ] && ! takes_several; then
	PATCH_ONE=${PATCH_ARGS[-1]}
	[[ " ${PATCH_ARGS[*]} " != *" "$PATCH" "* ]] || PATCH_ONE=$PATCH
	PATCH_ARGS=(--game-patch "$PATCH_ONE")
fi
# The game's present mode, when its page in the Decky plugin sets one; Kyty's default otherwise.
PRESENT_ARGS=()
PRESENT=$CONFIG/present-mode/$TITLE
present_mode=
if [ -f "$PRESENT" ]; then
	present_mode=$(head -1 "$PRESENT" | tr -d '[:space:]')
	case $present_mode in
	Fifo | Mailbox | Immediate) PRESENT_ARGS=(--present-mode "$present_mode") ;;
	esac
fi
# The refresh rate (--vblank-frequency) from the plugin's settings: the game's own file, else the global one.
VBLANK_ARGS=()
VBLANK_FILE=
vblank_hz=
for f in "$CONFIG/vblank/$TITLE" "$CONFIG/vblank-default"; do
	if [ -f "$f" ]; then
		VBLANK_FILE=$f
		vblank_hz=$(head -1 "$f" | tr -d '[:space:]')
		break
	fi
done
case $vblank_hz in
[0-9] | [0-9][0-9] | [0-9][0-9][0-9]) [ "$vblank_hz" -ge 30 ] && [ "$vblank_hz" -le 360 ] && VBLANK_ARGS=(--vblank-frequency "$vblank_hz") ;;
esac
# The audio output's channels (KYTY_AUDIO_CHANNELS: 2, 6 or 8) from the plugin's audio settings: the
# game's own file, else the global one; "auto" or no file leaves what the output device reports.
AUDIO_FILE=
audio_channels=
for f in "$CONFIG/audio/$TITLE" "$CONFIG/audio-default"; do
	if [ -f "$f" ]; then
		AUDIO_FILE=$f
		audio_channels=$(head -1 "$f" | tr -d '[:space:]')
		break
	fi
done
case $audio_channels in
2 | 6 | 8) export KYTY_AUDIO_CHANNELS=$audio_channels ;;
esac
# The console language (--console-language, a number in Kyty's list, src/common/localization.cpp): the game's own
# file, else the one for every game, else Steam's language from the shortcut's launch options (LANGUAGE_ARGS above).
# A file holds the language's code. A word that is no console language is not used, the log says so, and the next
# source decides.
CONSOLE_LOCALES=(ja-JP en-US fr-FR es-ES de-DE it-IT nl-NL pt-PT ru-RU ko-KR zh-Hant zh-Hans fi-FI sv-SE da-DK no-NO
	pl-PL pt-BR en-GB tr-TR es-419 ar-AE fr-CA cs-CZ hu-HU el-GR ro-RO th-TH vi-VN id-ID uk-UA)
for f in "$CONFIG/language/$TITLE" "$CONFIG/language-default"; do
	[ -f "$f" ] || continue
	language_word=$(head -1 "$f" | tr -d '[:space:]')
	language_number=
	for i in "${!CONSOLE_LOCALES[@]}"; do
		[ "${CONSOLE_LOCALES[$i]}" = "$language_word" ] && language_number=$i
	done
	if [ -n "$language_number" ]; then
		LANGUAGE_ARGS="--console-language $language_number"
		echo "console language: $language_word ($language_number) from $f" >> "$LOG"
		break
	fi
	echo "console language: $f holds '$language_word', not a console language: not used" >> "$LOG"
done
# Games run on the gamescope Xwayland Steam gives them, the base layer is set on the root one (:0).
# Kyty reads gamescope's state (VRR, refresh rate) on the root one too.
export DISPLAY=${DISPLAY:-:1}
export KYTYPS5_ROOT_DISPLAY=${KYTYPS5_ROOT_DISPLAY:-:0}
ROOT_DISPLAY=$KYTYPS5_ROOT_DISPLAY

# One game at a time: two Kyty on the native path fight over the same GPU queues. The lock is held
# for the whole session (the exit video too); a second launch leaves at once, Steam untouched. A restart keeps the
# descriptor it holds the lock on (exec passes it on): a new one could find the old one still held by a leftover child.
if [ -z "${KYTYPS5_RESTARTS:-}" ] || [ ! -e /proc/self/fd/9 ]; then
	exec 9>"$SHARE/.running"
fi
if ! flock -n 9; then
	echo "== $(date) $GAME: another game is running" >> "$LOG"
	next_says 0
	next_is_over
	# (last: whoever hears it may ask for this game again at once, and what is said of that start has to stay)
	[ "$(sed -n 's/^title=//p' "$SHARE/.running-title" 2>/dev/null)" = "$TITLE" ] || ended_by 1 not-started 'Another game runs'
	exit 1
fi

steam_unit_active() { [ "$(systemctl --user is-active steam-launcher.service 2>/dev/null)" = active ]; }

# An override written since login has not run yet. A later environment.d file may also have
# replaced STEAMCMD. Only the wrapper that actually started this Steam can keep the display up.
session_ready() {
	wrapper_installed "$1" && [ -n "${XDG_RUNTIME_DIR:-}" ] || return 1
	state=$XDG_RUNTIME_DIR/kytyps5-$1.steam
	[ -f "$state" ] && read -r boot wrapper child started < "$state" &&
		[ -n "$boot" ] && [ "$boot" = "$(cat /proc/sys/kernel/random/boot_id)" ] &&
		[[ $wrapper =~ ^[1-9][0-9]*$ && $child =~ ^[1-9][0-9]*$ && $started =~ ^[1-9][0-9]*$ ]] &&
		wrapper_pids "$1"
}
# The PIDs in the state file must still be this session's wrapper and the Steam it started: a stale
# file whose PIDs were reused in the same boot does not count.
wrapper_pids() {
	local cmd stat ppid
	cmd=$(tr '\0' ' ' < "/proc/$wrapper/cmdline" 2>/dev/null) && [[ $cmd = *"sessions.d/$1 "* ]] || return 1
	stat=$(cat "/proc/$child/stat" 2>/dev/null) || return 1
	read -r _ ppid _ <<< "${stat##*) }"
	[ "$ppid" = "$wrapper" ]
}
session_args=()
can_unload() {
	local client boot wrapper child started state
	steam_unit_active && return 0
	client=$(session_client) || return 1
	if ! session_ready "$client"; then
		if wrapper_installed "$client"; then
			echo "== $(date) Steam stays loaded. The session wrapper for $client is installed but does not run this Steam yet: log out of Gaming Mode and back in." >> "$LOG"
		elif systemctl --user cat steam-launcher.service >/dev/null 2>&1; then
			echo "== $(date) Steam stays loaded. steam-launcher.service is not active." >> "$LOG"
		else
			echo "== $(date) Steam stays loaded. No session wrapper for $client. Run $0 --install-session-wrapper and log out and back in." >> "$LOG"
		fi
		return 1
	fi
	# Ours, but from another release (an AppImage update does not touch the installed copy).
	cmp -s "$WRAPPER" "$SESSION_DIR/$client" ||
		echo "== $(date) The installed session wrapper for $client is from another KytyPS5-Native version. Run $0 --install-session-wrapper and log out and back in." >> "$LOG"
	session_args=(-E "KYTYPS5_SESSION=$client" -E "XDG_CONFIG_HOME=${XDG_CONFIG_HOME:-$HOME/.config}"
		-E "XDG_DATA_HOME=${XDG_DATA_HOME:-$HOME/.local/share}" -E "XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR")
	# gamescope-session-plus can give Steam the HDR socket name without writing gamescope-environment.
	if [ -n "${GAMESCOPE_WAYLAND_DISPLAY:-}" ]; then
		session_args+=(-E "GAMESCOPE_WAYLAND_DISPLAY=$GAMESCOPE_WAYLAND_DISPLAY")
	fi
}

# Unloading Steam: the rest runs in a systemd unit of its own, outside Steam's process tree (Steam is
# stopped by it), and this call returns at once, so Steam sees the shortcut as ended.
if [ "$KEEP_STEAM" = 0 ] && [ -z "${KYTYPS5_DETACHED:-}" ] && can_unload; then
	unit=kytyps5-$TITLE
	systemctl --user reset-failed "$unit" 2>/dev/null
	# The unit takes the lock itself: let it go here.
	exec 9>&-
	# MemorySwapMax=0: the emulator's own memory (heaps, thread stacks, the guest program, ~0.7 GB) stays
	# in RAM. With the GPU holding ~12 GiB the kernel swapped ~0.4 GB of it to disk and every touch was a
	# 0.1-0.25 ms disk read on a game thread: dozens per frame in the heaviest scenes. Page cache (game
	# data) is still reclaimable. KYTYPS5_SWAP=1 lets it swap again.
	swap=MemorySwapMax=0
	[ "${KYTYPS5_SWAP:-0}" = 1 ] && swap=MemorySwapMax=infinity
	# OOMPolicy=continue: when memory runs out the kernel ends the upscaler's helper first, on purpose (Kyty marks it so), and
	# the game goes on with its own upscaler. systemd's default would then stop the whole unit, the game with it.
	exec systemd-run --user --collect --quiet --unit="$unit" -p "$swap" -p OOMPolicy=continue -E KYTYPS5_DETACHED=1 -E DISPLAY="$DISPLAY" \
		-E KYTYPS5_ROOT_DISPLAY="$KYTYPS5_ROOT_DISPLAY" -E HOME="$HOME" "${session_args[@]}" "$0" "$@"
fi
rm -f "$SHARE/data/.ended-$TITLE"
[ -n "${KYTYPS5_RESTARTS:-}" ] || rm -f "$RUNTIME/kytyps5-stopped" # (of a run whose script was ended before it could take it away)
running_is runs
trap 'stop_setup; stopped; vrr_back; hdr_back; exit 143' TERM INT HUP
# On the screen or in a headset, for this one start, whatever is set for the game. It stays through a restart from the Home menu.
PLAY_ON=${KYTYPS5_PLAY_ON:-}
if [ -z "${KYTYPS5_RESTARTS:-}" ]; then
	PLAY_ON=
	if next_says 180 && [ "$next_id" = "$TITLE" ]; then
		case $next_word in screen | headset) PLAY_ON=$next_word ;; esac
	fi
	next_is_over
fi
unset KYTYPS5_PLAY_ON
[ -z "$PLAY_ON" ] || export KYTYPS5_PLAY_ON=$PLAY_ON
# ~/.config/KytyPS5-Native/env/<title id>: environment variables for this game's Kyty only, a NAME=VALUE a
# line (# starts a comment). Read here, after the detach above, so the game unit gets these settings too.
if [ -f "$CONFIG/env/$TITLE" ]; then
	while IFS= read -r line || [ -n "$line" ]; do
		line=$(printf '%s' "${line%%#*}" | sed 's/^[[:space:]]*//; s/[[:space:]]*$//')
		printf '%s' "$line" | grep -Eq '^[A-Za-z_][A-Za-z0-9_]*=' && export "$line"
	done < "$CONFIG/env/$TITLE"
fi

APPID=${SteamAppId:-${SteamGameId:-0}}
stop_session_steam() {
	local client=$1 delay pid boot wrapper child started i
	[ "$(session_client)" = "$client" ] && session_ready "$client" || return 1
	pid=$child
	delay=$((started + 21 - EPOCHSECONDS))
	[ "$delay" -le 0 ] || sleep "$delay"
	session_ready "$client" && [ "$child" = "$pid" ] || return 1
	printf '%s %s %s %s %s\n%s\n%s\n' "$boot" "$$" "$EPOCHSECONDS" "$child" "kytyps5-$TITLE" \
		"$HERE/kytyps5-decky.py" "$LOG" > "$state.pause.new" && mv "$state.pause.new" "$state.pause" || return 1
	# Steam can return from -shutdown before the client exits. Wait for the wrapper to take
	# over, and only signal its own child if Steam does not answer.
	timeout -k 2 10 steam -shutdown >> "$LOG" 2>&1
	for ((i=0; i<60; i++)); do
		[ -e "$state" ] || return 0
		if [ "$i" = 10 ] && session_ready "$client" && [ "$child" = "$pid" ]; then
			kill -TERM "$pid" 2>/dev/null
		fi
		sleep 1
	done
	# Leave the flag: removing it while Steam may still exit would let the wrapper end the session.
	# With its owner gone, the wrapper honours it for five minutes and then starts Steam again.
	return 1
}
# gamescope's frame limit (GAMESCOPE_FPS_LIMIT on its root window, 0: none) as the player has set it in Steam. Seen on 2026-12-29, on one
# box: 3.6 s after Steam's start the property became 60 and stayed so, while Steam's own settings and its Performance page said 120. Kyty
# goes by the property, so at 60 frame generation 2x had 30 real frames. Nothing is put back afterwards: the property is written anew after Steam's start.
steam_frame_limit() {
	local want is
	want=$(head -1 "$CONFIG/steam-frame-limit" 2>/dev/null | tr -d '[:space:]')
	[[ $want =~ ^(0|[1-9][0-9]{0,3})$ ]] || return 0
	is=$(DISPLAY=$ROOT_DISPLAY timeout 5 xprop -root GAMESCOPE_FPS_LIMIT 2>/dev/null)
	case $is in
	*' = '*) is=${is##* = } ;;
	*'not found'* | *'no such atom'*) is=0 ;; # (never set: no limit)
	*) return 0 ;; # (no xprop, or no display)
	esac
	[ "$is" != "$want" ] || return 0
	if DISPLAY=$ROOT_DISPLAY timeout 5 xprop -root -f GAMESCOPE_FPS_LIMIT 32c -set GAMESCOPE_FPS_LIMIT "$want" 2>/dev/null; then
		echo "== $(date) frame limit: from $is to $want, as set in Steam (0: none)" >> "$LOG"
	else
		echo "== $(date) frame limit: left at $is, $want as set in Steam could not be set" >> "$LOG"
	fi
}
# KYTYPS5_SERIES_STEAM_DOWN=1 (with KYTYPS5_DETACHED=1): a test series unloaded Steam once (series-steam.sh) and
# brings it back itself: show the game as without Steam, but leave Steam and Decky alone here.
if [ -n "${KYTYPS5_DETACHED:-}" ] && [ -z "${KYTYPS5_SERIES_STEAM_DOWN:-}" ]; then
	if [ -n "${KYTYPS5_SESSION:-}" ]; then
		state=$XDG_RUNTIME_DIR/kytyps5-$KYTYPS5_SESSION.steam
		if [ -z "${KYTYPS5_RESTARTS:-}" ] && ! stop_session_steam "$KYTYPS5_SESSION"; then
			echo "== $(date) Steam did not stop within a minute under the session wrapper. If it quits later, the wrapper starts it again. Try again, or use --keep-steam." >> "$LOG"
			exit 1
		fi
	fi
	# The plugins come back first, so that Steam's frontend finds them when it connects to Decky. The
	# timeout keeps a Decky that does not answer from holding Steam back. mangoapp (Steam's performance
	# overlay) comes back after Steam if it ran when the game started: $SHARE/.mangoapp-was-on, written below,
	# outlives a restart's exec. The Home menu's "After the game" for the Decky plugin (Settings > System:
	# $SHARE/decky-install-request) is done before Steam starts, so that Steam loads the new plugin.
	restore_steam() {
		if [ -n "${KYTYPS5_SESSION:-}" ]; then
			rm -f "$state.pause"
			return
		fi
		touch "$RUNTIME/kytyps5-steam-back" 2>/dev/null
		systemd-run --user --collect --quiet /bin/sh -c \
			'timeout 90 python3 "$1" enable >> "$2" 2>&1; timeout 240 python3 "$1" install --pending >> "$2" 2>&1
			systemctl --user unmask --runtime steam-launcher.service; systemctl --user start steam-launcher.service
			if [ -e "$3" ]; then rm -f "$3"; systemctl --user start gamescope-mangoapp.service; fi; rm -f "$4"' \
			sh "$HERE/kytyps5-decky.py" "$LOG" "$SHARE/.mangoapp-was-on" "$RUNTIME/kytyps5-steam-back"
	}
	trap restore_steam EXIT
	# A stop sends SIGTERM, on which bash may skip the EXIT trap: restore there too.
	trap 'trap - EXIT; stop_setup; stopped; vrr_back; hdr_back; restore_steam; exit 143' TERM INT HUP
	# A restart: Steam, mangoapp and Decky's plugins are down already (the traps above bring them back at the end).
	if [ -z "${KYTYPS5_RESTARTS:-}" ]; then
		# Steam stopped while it is still starting hangs in its stop: let it have been up for 20 s first.
		if [ -z "${KYTYPS5_SESSION:-}" ]; then
			started=$(systemctl --user show steam-launcher.service -p ActiveEnterTimestampMonotonic --value)
			if [ "${started:-0}" -gt 0 ]; then
				up=$(( $(awk '{printf "%d", $1 * 1000000}' /proc/uptime) - started ))
				[ "$up" -lt 20000000 ] && sleep $(( (20000000 - up) / 1000000 + 1 ))
			fi
			systemctl --user mask --runtime steam-launcher.service
			systemctl --user stop steam-launcher.service
		fi
		rm -f "$SHARE/.mangoapp-was-on"
		if systemctl --user is-active -q gamescope-mangoapp.service 2>/dev/null; then
			touch "$SHARE/.mangoapp-was-on"; systemctl --user stop gamescope-mangoapp.service
		fi
		# Decky and its plugins run without Steam and hold memory the game needs: they are stopped (see
		# kytyps5-decky.py) and come back when the game is left. Steam is stopped by now, so no frontend
		# holds Decky's websocket.
		timeout 90 python3 "$HERE/kytyps5-decky.py" disable >> "$LOG" 2>&1
		steam_frame_limit
	fi
fi
# (between the two emulators of a restart there was none that the service could end)
if is_unwanted; then
	rm -f "$RUNTIME/kytyps5-stopped"
	stopped
	exit 143
fi

# The window is fullscreen at the connected display's native mode, so the swapchain matches the screen.
SCREEN=${KYTYPS5_SCREEN:-$(for st in /sys/class/drm/card*-*/status; do
	[ "$(cat "$st")" = connected ] && head -1 "$(dirname "$st")/modes" && break; done)}
SCREEN=${SCREEN:-1920x1080}
# Without Steam gamescope keeps the Xwayland at 1280x800: set it the way Steam does for a game.
[ -n "${KYTYPS5_DETACHED:-}" ] && DISPLAY=$ROOT_DISPLAY xprop -root -f GAMESCOPE_XWAYLAND_MODE_CONTROL 32c \
	-set GAMESCOPE_XWAYLAND_MODE_CONTROL "1,${SCREEN%x*},${SCREEN#*x},1" 2>/dev/null

# What gamescope shows: Kyty sets the app id in KYTY_GAMESCOPE_APPID on its window (gamescope shows only
# windows of the app in front). With Steam: the shortcut's app id. Without Steam: our own ids, and the
# base layer on the root window (:0) picks the one in front.
GAME_APPID=$APPID
VIDEO_APPID=$APPID
[ -n "${KYTYPS5_DETACHED:-}" ] && GAME_APPID=424242 VIDEO_APPID=424243
front() {
	[ -n "${KYTYPS5_DETACHED:-}" ] && DISPLAY=$ROOT_DISPLAY xprop -root -f GAMESCOPECTRL_BASELAYER_APPID 32co \
		-set GAMESCOPECTRL_BASELAYER_APPID "$1" 2>/dev/null
}
# Present while a video plays: the game is not brought back in front over it.
VIDEO_FLAG=$SHARE/.video
play_video() {
	[ "$LAUNCHER" = 0 ] && [ -f "$1" ] || return 0
	touch "$VIDEO_FLAG"
	front "$VIDEO_APPID"
	KYTY_GAMESCOPE_APPID=$VIDEO_APPID "$EMU" --play-video "$1" >> "$LOG" 2>&1
	rm -f "$VIDEO_FLAG"
}

if [ "$LAUNCHER" = 1 ]; then
	cd "$HERE"
	echo "KytyPS5-Native: $TITLE, log in $LOG"
else
	cd "$SHARE/data"
fi
[ -n "${KYTYPS5_RESTARTS:-}" ] || play_video "$CONFIG/boot.webm"

# Notices Kyty shows in its trophy toast once the game is up, a line each.
NOTICE_TITLES=""
NOTICE_TEXTS=""
notice() {
	NOTICE_TITLES="${NOTICE_TITLES:+$NOTICE_TITLES$'\n'}$1"
	NOTICE_TEXTS="${NOTICE_TEXTS:+$NOTICE_TEXTS$'\n'}$2"
}
# On the PS5's APU: the kernel config the native backend wants (README, Requirements). The patched
# amdgpu (bc250_gfx_queues) brings its own queue options; GTT and the scheduler still count.
for dev in /sys/class/drm/card*/device; do
	case "$(cat "$dev/vendor" 2>/dev/null):$(cat "$dev/device" 2>/dev/null)" in
	0x1002:0x13fe | 0x1002:0x13da | 0x1002:0x13fc)
		param() { cat "/sys/module/amdgpu/parameters/$1" 2>/dev/null; }
		off=""
		# The limit ttm runs with: a command line can hold ttm.pages_limit twice and the last one wins.
		[ "$(cat /sys/module/ttm/parameters/pages_limit 2>/dev/null)" = 3670016 ] || off="$off, GTT 14 GiB"
		[ "$(param sched_policy)" = 2 ] || off="$off, sched_policy=2"
		if [ ! -e /sys/module/amdgpu/parameters/bc250_gfx_queues ]; then
			[ "$(param vm_update_mode)" = 0 ] || off="$off, vm_update_mode=0"
			[ "$(param cwsr_enable)" = 0 ] || off="$off, cwsr_enable=0"
		fi
		[ -n "$off" ] && notice "Not the recommended kernel config" "Off: ${off#, }. Kernel config in the Decky plugin"
		break ;;
	esac
done
# The Decky plugin leaves this when a newer release is out.
[ -s "$CONFIG/update-available" ] &&
	notice "KytyPS5-Native update available" "$(head -1 "$CONFIG/update-available"): update it in the Decky plugin"
[ -n "$NOTICE_TITLES" ] && export KYTY_NOTICE_TITLE="$NOTICE_TITLES" KYTY_NOTICE_TEXT="$NOTICE_TEXTS"

# HDR, unless the Decky plugin's HDR toggle is off ($CONFIG/sdr; on by default again since ASTRO BOT's
# washed-out HDR, issue #7, was fixed in c7fe8da4): when gamescope outputs HDR (Steam's display setting),
# Kyty gets an HDR10 swapchain.
# With Steam stopped, the gamescope WSI layer (which offers the HDR10 formats) is asked for here; Kyty
# falls back to SDR when the surface offers no HDR10 format.
HDR_ARGS=
hdr_want=1
[ -e "$CONFIG/sdr" ] && hdr_want=0
case $(head -1 "$CONFIG/hdr/$TITLE" 2>/dev/null | tr -d '[:space:]') in
on) hdr_want=1 ;;
off) hdr_want=0 ;;
esac
HDR_FB= HDR_FB_DETAIL=  # (HDR asked for and not given, as a code of FALLBACK_REASONS: the python block below reports it, gaps.md G47)
hdr_display=$(DISPLAY=$ROOT_DISPLAY xprop -root GAMESCOPE_DISPLAY_HDR_ENABLED 2>/dev/null | awk '{print $NF}')
[ "$(head -1 "$CONFIG/hdr/$TITLE" 2>/dev/null | tr -d '[:space:]')" = on ] && [ "$hdr_display" != 1 ] &&
	HDR_FB=screen_not_hdr
if [ "$hdr_want" = 1 ] && [ "$hdr_display" = 1 ]; then
	# Fall back to the session file if Steam did not supply the Wayland socket name.
	: "${GAMESCOPE_WAYLAND_DISPLAY:=$(sed -n 's/^GAMESCOPE_WAYLAND_DISPLAY=//p' \
		"${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/gamescope-environment" 2>/dev/null)}"
	if [ -n "$GAMESCOPE_WAYLAND_DISPLAY" ]; then
		HDR_ARGS=--hdr
		export ENABLE_GAMESCOPE_WSI=1 GAMESCOPE_WAYLAND_DISPLAY
	else
		HDR_FB=hdr_unreached HDR_FB_DETAIL="no gamescope Wayland socket"
	fi
fi
# The PS5 user name (--user-name): what a game shows as the player and may write into its saves' descriptions.
# $CONFIG/user-name: the name on its first line. Without that file, $CONFIG/user-name-steam (empty; the plugin's
# "PS5 user name" row) takes the Steam name of the account last signed in (Steam's config/loginusers.vdf). Control
# characters are dropped and a name longer than Kyty's 16 bytes is cut on a whole character. No file, or no usable
# name: no argument, so Kyty's own "Kyty", as before. The log gets where the name came from and its length, not the name.
USER_ARGS=()
if [ -s "$CONFIG/user-name" ] || [ -e "$CONFIG/user-name-steam" ]; then
	user_name=$(CONFIG=$CONFIG python3 -I - 2>>"$LOG" <<'PY'
import os, re, sys, unicodedata
config, home = os.environ["CONFIG"], os.environ.get("HOME", "")


def clean(text):
    """Without control characters and outer blanks, at most 16 bytes of UTF-8 ending on a whole character."""
    text = "".join(c for c in text if unicodedata.category(c)[0] != "C").strip()
    return text.encode()[:16].decode("utf-8", "ignore").strip(), len(text.encode())


def steam_name():
    for base in (".local/share/Steam", ".steam/steam"):
        try:
            with open(os.path.join(home, base, "config/loginusers.vdf"), encoding="utf-8", errors="replace") as f:
                text = f.read(1 << 20)
        except OSError:
            continue
        users = []
        for block in re.findall(r'"\d+"\s*\{([^{}]*)\}', text):
            keys = {k.lower(): re.sub(r"\\(.)", r"\1", v) for k, v in re.findall(r'"((?:[^"\\]|\\.)*)"\s+"((?:[^"\\]|\\.)*)"', block)}
            if keys.get("personaname"):
                users.append((keys.get("mostrecent") == "1", keys["personaname"]))
        if users:
            return sorted(users, key=lambda u: not u[0])[0][1]
    return None


source, raw = "the user-name file", None
try:
    with open(os.path.join(config, "user-name"), encoding="utf-8", errors="replace") as f:
        raw = f.readline()
except OSError:
    pass
if raw is None or not clean(raw)[0]:
    raw = None
    if os.path.lexists(os.path.join(config, "user-name-steam")):
        source, raw = "the Steam name", steam_name()
        if raw is None:
            print("user name: asked for the Steam name, none found in Steam's loginusers.vdf: Kyty's own", file=sys.stderr)
            sys.exit(0)
if raw is None:
    print("user name: the user-name file holds no usable name: Kyty's own", file=sys.stderr)
    sys.exit(0)
name, full = clean(raw)
if not name:
    print(f"user name: {source} holds no usable name: Kyty's own", file=sys.stderr)
    sys.exit(0)
cut = f", cut from {full} bytes" if full > len(name.encode()) else ""
print(f"user name: from {source}, {len(name.encode())} bytes{cut}", file=sys.stderr)
sys.stdout.write(name)
PY
	)
	[ -n "$user_name" ] && USER_ARGS=(--user-name "$user_name")
fi
# A game with a tested upscaler profile (title-profiles/*.json naming its title id, or one of its other regions' in
# the profile's "title_ids", and its version; the one made from this very executable first) runs with it: Kyty hooks
# the game's TAA or FSR3 there and checks the live bindings before it replaces anything. The profile is copied to the
# user's profile store (upscaler-profiles/tested), where Kyty keeps its calibration and runtime results next to it.
# title-defaults/<title id>.json says what is on by default (the in-game menu's last choice wins over it): upscaler, preset, output, frame generation, present mode,
# and variables of its own ("env"; "env_framegen" when frame generation is on). A
# profile with render presets (runtime.taa.startup_render_presets) renders the preset's size: its patch is applied
# when the executable holds the bytes the patch replaces and either an HLX upscaler runs or, with the game's own TAA,
# the player chose the preset (KYTY_UPSCALE_PRESET in the env file or the menu file; never title-defaults' preset).
# HLX: the helper (hlx/ next to this script, built with the package or the AppImage), the official HelixSR release
# (helixsr/ next to this script in the AppImage, else the helixsr package's /usr/share/helixsr; its FSR 4 DLL is
# unpacked into ~/.local/share/KytyPS5-Native/hlx) and Proton 11.0 (proton-cachyos-native-bc250, or Steam's Proton 11.0). Without them an HLX upscaler falls back to the game's own.
# Variables from the env file above win.
EXTRA_ARGS=()
DLSS_CHOSEN=
mapfile -d '' SETTINGS_ENV < <(env -0) # (choose_settings_again)
choose_settings() {
SETUP=$(HDR=$HDR_ARGS HDR_FB=$HDR_FB HDR_FB_DETAIL=$HDR_FB_DETAIL HERE=$HERE CONFIG=$CONFIG SHARE=$SHARE TITLE=$TITLE GAME=$GAME EMU=$EMU PRESENT_SET=${#PRESENT_ARGS[@]} \
	python3 -I - "$PARAM" 2>>"$LOG" <<'PY'
import filecmp, glob, hashlib, json, os, shlex, shutil, subprocess, sys, time, zipfile
E = os.environ
user_upscaler = E.get('KYTY_UPSCALER', '')  # from the env file: the player's choice, kept as it is
user_preset = E.get('KYTY_UPSCALE_PRESET', '')  # likewise: the env file's (or the launcher's) render preset
env_preset = user_preset  # (the env file's alone: the menu file's is added to user_preset below)
here, config, share, title, game = E['HERE'], E['CONFIG'], E['SHARE'], E['TITLE'], E['GAME']
out = []
# An upscaler of Kyty's (UPSCALER_LABEL): HLX's (helper, their names begin with hlx_) or FSR 3.1.6 (Kyty), both served at the profile's composite (nativeUpscaler.cpp
# GetMode, Mode::Hlx). The render presets, the title's output and the HDR check below are theirs alike. QSSR where its switches let it run (qssr_may): without
# them Kyty runs the game's own and says why, so the start is one for that. The choice is passed on as it is.
def kyty_upscaler(v): return v != 'game' and v in UPSCALER_LABEL and (v != 'qssr' or qssr_may)


# An empty line in the game's env file (NAME=) is a value too: "as Kyty does without it". The title's defaults and env-default leave it so (#109);
# env_stock_kernel does not, it keeps the title from running into a kernel without the BC-250 patches. Kyty does not see such a name (the end of this).
EMPTY = {k for k in E if k.startswith('KYTY') and E[k] == ''}
def export(name, value, force=False, over_empty=True):
    if force or (not E.get(name) and (over_empty or name not in EMPTY)):
        E[name] = str(value)
        out.append('export %s=%s' % (name, shlex.quote(str(value))))
# Switches that were called something else. Each file's line gets the new name where the file is read: Kyty itself sees the names, not the files,
# and would let the new name in env-default win over the former one in the game's env file.
FORMER_NAMES = {'KYTY_PPSA38500_TEMPORAL': 'KYTY_UPSCALER_EXACT_INPUTS', 'KYTY_MAKO_FG_PACE': 'KYTY_FRAMEGEN_PACE',
                'KYTY_MAKO_FG_PACE_LEAD': 'KYTY_FRAMEGEN_PACE_LEAD', 'KYTY_MAKO_FG_DRAW_AHEAD': 'KYTY_FRAMEGEN_DRAW_AHEAD',
                'KYTY_MAKO_FG_PACE_LOG': 'KYTY_FRAMEGEN_PACE_LOG'}
def name_now(name):
    if name in FORMER_NAMES: print('kytyps5-run: %s is called %s now' % (name, FORMER_NAMES[name]), file=sys.stderr)
    return FORMER_NAMES.get(name, name)
for k in FORMER_NAMES:
    if E.get(k): export(name_now(k), E[k])
    elif k in EMPTY: EMPTY.add(name_now(k))
# No silent fallbacks (gaps.md G47, design decision 9): a choice that does not run as asked is logged, shown as a notice
# once the game is up, and passed to Kyty as KYTY_FALLBACKS ("row|asked|running|why;...", picture/control/fallbacks.h
# ParseFallbacks), whose menu status line and plan file (Decky) say it. Labels as the catalog's.
# why: for the player, without a final full stop. detail: the technical cause, for the log only.
# BEGIN image-options: written by tools/image-options/gen_image_options.py from beta/image-options.json
UPSCALER_LABEL = {
    'game': 'Game',
    'qssr': 'QSSR',
    'fsr3': 'FSR 3.1.6 (Kyty)',
    'hlx_fsr4': 'HLX FSR 4.1.2 Lite',
    'hlx_fsr4_full': 'HLX FSR 4.1.2 Full',
    'hlx_dlss_e': 'HLX DLSS (Model E)',
}
SWITCHES = {'KYTY_QSSR': True}  # what each is where nobody has set it
KYTY_OUTPUTS = ('1800', '1440', '1080')  # the outputs below 4K that Kyty's upscalers can fill
FALLBACK_REASONS = {
    'files_missing': ("files missing", "Its files are missing on this PC"),
    'only_sdr': ("only without HDR", "It works only without HDR in this game. HDR: Decky, Settings"),
    'other_version': ("other game version", "It isn't available for this version of the game"),
    'hdr_unreached': ("no HDR from Steam", "Kyty could not reach Steam's HDR output"),
    'set_up_stopped': ("set-up stopped", "Its set-up was stopped"),
    'set_up_failed': ("set-up failed", "Its set-up failed"),
    'set_up_off': ("not set up", "It is not set up, and KYTYPS5_HLX_DLSS_AUTO=0 is set"),
    'no_set_up': ("not set up", "It is not set up, and this Kyty has no set-up for it"),
    'screen_not_hdr': ("screen not in HDR", "The screen is not in HDR. Turn HDR on in Steam, Settings, Display"),
    'no_proton': ("no Proton 11.0", "Proton 11.0 is missing. Install it from Steam"),
    'plan_failed': ("couldn't prepare", "The size could not be prepared"),
    'needs_fixed': ("needs Fixed", "{x} needs one fixed size"),
    'own_size_only': ("only its own size", "This version of the game renders at its own size only"),
    'flag_off': ("off by a flag", "A flag switches it off: Decky, Flags"),
    'needs_game': ("Kyty upscaler on", "It works only with Upscaler: Game"),
    'not_this_game': ("not in this game", "It is not available for this game"),
}
# END image-options
FALLBACKS, NOTICES = [], []
# runs: (the menu file's value of what runs, its name). code: FALLBACK_REASONS; x is its {x}, more follows its text. waits: it comes by itself at
# another start, so the choice stays the player's. The fields: picture/control/fallbacks.h, ParseFallbacks.
def fallback(row, asked, runs, code, detail='', waits=False, x='', more=''):
    brief, why = (t.replace('{x}', x) for t in FALLBACK_REASONS.get(code, (code, code)))
    why += more
    print('kytyps5-run: %s: asked %s, running %s: %s%s' % (row, asked, runs[1], why, ' (%s)' % detail if detail else ''), file=sys.stderr)
    clean = lambda s: ' '.join(str(s).replace('|', '/').replace(';', ',').split())[:120]
    if len(FALLBACKS) == 16: return
    FALLBACKS.append('|'.join(clean(f) for f in (row, asked, runs[1], why, 'paused' if waits else 'off', runs[0], code)))
    # "Upscaler: Game" / "Not HLX FSR 4.1.2 Lite: files missing"; one that comes by itself: "Upscaler" / "HLX DLSS (Model E) paused: set-up stopped"
    label = {'upscaler': 'Upscaler', 'framegen': 'Frame generation', 'output': 'Upscale to', 'source': 'Upscaling mode', 'hdr': 'HDR',
             'render': 'Render resolution', 'hlx_backend': 'HLX DLSS backend'}.get(row, row.replace('_', ' ').capitalize())
    # (HDR's title is its row; and without a set-up nothing comes by itself, though the choice stays)
    NOTICES.append((label, 'SDR, not HDR: ' + brief) if row == 'hdr' else (label, '%s paused: %s' % (asked, brief)) if waits and code not in ('set_up_off', 'no_set_up') else ('%s: %s' % (label, runs[1][:1].upper() + runs[1][1:]), 'Not %s: %s' % (asked, brief)))
def upscaler_runs(key): return key, UPSCALER_LABEL.get(key, key)
KYTYS_PICK = ('', "Kyty's pick")  # (Kyty itself says which: upscalerPick.h)
# A switch as Kyty will see it: the game's env file, else the title's defaults, else the first line of env-default that has a value (both are taken over further
# below). And read as Kyty reads it (picture/control/switches.cpp, On and NotOff; the plugin's _qssr too): the first character counts.
def every_game(name):
    try:
        with open(os.path.join(config, 'env-default'), encoding='utf-8', errors='replace') as f:
            lines = (line.split('#', 1)[0].strip().partition('=') for line in f.read(1 << 20).splitlines())
            return next((v.strip() for k, _, v in lines if k == name and v.strip()), '')
    except OSError: return ''
def switch_on(name, usual):
    title_has = (defaults.get('env') or {}).get(name) if isinstance(defaults, dict) else None
    v = '' if name in EMPTY else E.get(name) or str(title_has or '') or every_game(name)
    return not v.startswith('0') if usual else v.startswith('1')
def load(path):
    try:
        with open(path, encoding='utf-8') as f: return json.load(f)
    except (OSError, ValueError): return None
# Of HLX DLSS's set-up, from the menu file: that the player has asked for it, and the upscaler that ran when HLX DLSS was chosen
dlss_asked, dlss_before = False, ''
# The in-game menu's last choice of upscaler, FSR 3.1.6 sharpening, frame generation and flip rate cap (Kyty writes $CONFIG/menu/<title id> when they are
# switched there): it wins over title-defaults and over the env file's line for the same name (below). KYTY_UPSCALE_PRESET (render resolution) and
# KYTY_UPSCALE_OUTPUT (output resolution) lines there are the player's choices, from the menu's rows for the next start
# or the Decky plugin; no line = the game's own size (as on a PS5). KYTY_HLX_BACKEND (d3d12 or vulkan): the menu's HLX
# DLSS backend row (no line: D3D12, the default). KYTY_RENDER_RESOLUTION (game, fixed:<H>; scale:<N> where the engine has limits to set): the menu's and
# the plugin's Render resolution rows, read by Kyty itself for a title with a backend for them (PPSA38500's live render
# scale with its own TAA, Ghost of Yotei's mapped table); no line: the title default. KYTY_HLX_DESPECKLE (0 or 2):
# the menu's and the plugin's Despeckle row (the composite route's scene clean-up; Kyty's menu changes it live); no line: 1.
# KYTY_TONE_CURVE (game, vanilla_plus): their Tone curve row, of a title whose tone table is known (live too); no line: game.
# KYTY_PAD_GLYPHS (0, auto, ps, xbox, steam, switch): the menu's Controller prompts row; no line: auto (the default).
# The image pipeline's rows (beta/image-options.json): KYTY_SHARPEN (game, off, 1..10; Kyty moves the former
# KYTY_UPSCALER_SHARPNESS / KYTY_POSTFX_SHARPEN lines to it at the first start), KYTY_IMAGE_SOURCE (standard, pssr: below),
# KYTY_QSSR_AGAIN=<when that run began> (the plugin's Try again): QSSR may start although that run with it did not end in order,
# and frame generation's under Advanced (KYTY_MAKO_FG_VARIANT, _HUD_MASK, KYTY_FRAMEGEN_DRAW_AHEAD, _PACE_LEAD; a menu file from before
# the variant row may still hold KYTY_MAKO_FG_RUNTIME / _MOTION lines, taken until Kyty rewrites the file).
user_output = E.get('KYTY_UPSCALE_OUTPUT', '')  # the env file's output resolution (title-defaults' is not the player's)
menu = os.path.join(config, 'menu', title)
export('KYTY_MENU_SETTINGS', menu, force=True)
menu_set = set()  # the keys taken from the menu file
# The menu and the env file (2026-12-20): for a name the menu file may hold, its line wins over the env file's, which is
# then only the value a game starts with until the player picks one in the menu or the plugin. KYTYPS5_PIN=<names,
# comma-separated, or all> (the env file, for a test series or a setting the menu must not change) keeps the env file's
# value of those names: the menu file's line is not taken and the Home menu greys the row with "Set by the env file"
# (gaps.md G21). KYTY_ENV_FILE_KEYS: the pinned image pipeline rows' keys (beta/image-options.json menu_key; a Decky
# test compares them) that are set. Names only.
PINNED = {FORMER_NAMES.get(x.strip(), x.strip()) for x in E.get('KYTYPS5_PIN', '').split(',') if x.strip()}
def pinned(k): return 'all' in PINNED or k in PINNED
IMAGE_ROW_KEYS = ('KYTY_RENDER_RESOLUTION', 'KYTY_UPSCALER', 'KYTY_IMAGE_SOURCE', 'KYTY_SHARPEN', 'KYTY_HLX_DESPECKLE', 'KYTY_TONE_CURVE',
                  'KYTY_FRAMEGEN', 'KYTY_UPSCALE_OUTPUT', 'KYTY_FLIP_RATE', 'KYTY_HLX_BACKEND',
                  'KYTY_HELIXSR_FG_SIZE', 'KYTY_MAKO_FG_VARIANT', 'KYTY_FRAMEGEN_DRAW_AHEAD', 'KYTY_MAKO_FG_HUD_MASK', 'KYTY_FRAMEGEN_PACE_LEAD',
                  'KYTYPS5_TRINITY')
export('KYTY_ENV_FILE_KEYS', ','.join(k for k in IMAGE_ROW_KEYS if E.get(k) and pinned(k)), force=True)
try:
    with open(menu, encoding='utf-8') as f:
        for line in f:
            k, _, v = line.strip().partition('=')
            if FORMER_NAMES.get(k) in menu_set: continue  # (both names: the new one counts)
            k = FORMER_NAMES.get(k, k)
            if k == 'KYTY_DLSS_SETUP_ASKED': dlss_asked = v == '1'
            if k == 'KYTY_UPSCALER_BEFORE' and v in UPSCALER_LABEL: dlss_before = v
            if (k in ('KYTY_UPSCALER', 'KYTY_FRAMEGEN', 'KYTY_FLIP_RATE', 'KYTY_UPSCALE_PRESET', 'KYTY_UPSCALE_OUTPUT',
                     'KYTY_UPSCALER_SHARPNESS', 'KYTY_HLX_BACKEND', 'KYTY_RENDER_RESOLUTION',
                     'KYTY_HLX_DESPECKLE', 'KYTY_TONE_CURVE', 'KYTY_PAD_GLYPHS', 'KYTY_SHARPEN', 'KYTY_IMAGE_SOURCE',
                     'KYTY_MAKO_FG_VARIANT', 'KYTY_MAKO_FG_RUNTIME', 'KYTY_MAKO_FG_MOTION', 'KYTY_FRAMEGEN_DRAW_AHEAD', 'KYTY_MAKO_FG_HUD_MASK',
                     'KYTY_FRAMEGEN_PACE_LEAD', 'KYTY_HELIXSR_FG_SIZE', 'KYTY_QSSR_AGAIN')
                    or k.startswith('KYTY_POSTFX_')) \
                    and v and not (E.get(k) and pinned(k)):
                if E.get(k) and E[k] != v:
                    print("kytyps5-run: %s=%s from the menu file; the env file's %s is not pinned (KYTYPS5_PIN)" % (k, v, E[k]), file=sys.stderr)
                export(k, v, force=True)
                menu_set.add(k)
                if k == 'KYTY_UPSCALER': user_upscaler = v
                if k == 'KYTY_UPSCALE_PRESET': user_preset = v
                if k == 'KYTY_UPSCALE_OUTPUT': user_output = v
except OSError: pass
# Post-processing's colour LUT (KYTY_POSTFX_LUT): $CONFIG/lut/<title id>.cube when there is one and nothing above named one.
lut = os.path.join(config, 'lut', title + '.cube')
if os.path.isfile(lut): export('KYTY_POSTFX_LUT', lut)
try: version = json.loads(sys.argv[1]).get('contentVersion', '')
except ValueError: version = ''
# Upscaling mode PS5 Pro (the menu's and Decky's row, KYTY_IMAGE_SOURCE=pssr): the PSSR route for a title that has one
# (its file is there: loader/pssrUnlockFile.h). Kyty checks the rest at start (pssrUnlockInstall.h) and logs why
# it refuses. An env file's KYTY_PSSR_BASE wins.
# Another region's ID of a title Kyty's features are keyed by (beta/image-options.json "region_of"; the Decky tests check
# this copy): gaps.md G17. Each feature checks the version and the executable's bytes itself.
REGION_OF = {'PPSA01547': 'PPSA38500', 'PPSA29660': 'PPSA38500', 'PPSA01342': 'PPSA01341'}
profile_dirs = [os.path.join(here, 'title-profiles'), '/usr/share/kytyps5-native/title-profiles']
# The route of this title and version, title-profiles/<title id>-<version>.pssr.json (Kyty and the plugin read the same file). None: there is
# none. True: no upscaler profile, so a Kyty upscaler runs only on the route and implies it (picture/control/imageOptions.cpp: the Source
# row shows PSSR, Standard greyed).
def pssr_route():
    name = '%s-%s.pssr.json' % (REGION_OF.get(title, title), version)
    path = next((p for p in (os.path.join(d, name) for d in profile_dirs) if os.path.isfile(p)), None)
    if not path: return None
    route = load(path)
    if isinstance(route, dict) and route.get('schema') == 'kyty-pssr-route': return route.get('without_profile') is True
    print('kytyps5-run: %s cannot be read: no PSSR route' % path, file=sys.stderr)
    return None
_route = pssr_route()
defaults = None
for d in (os.path.join(here, 'title-defaults'), '/usr/share/kytyps5-native/title-defaults'):
    path = os.path.join(d, title + '.json')
    defaults = load(path)
    if defaults is None and os.path.exists(path):
        print('kytyps5-run: %s is not readable JSON: this title runs without its defaults' % path, file=sys.stderr)
    if defaults is not None: break
if defaults is None: defaults = {}  # (a title with a profile or a PSSR route and no file: the helper is set up for it below too)
# HLX DLSS is built on this PC before a start of the game (helix_dlss_first_start, after this). Here: what the shell needs for that,
# DLSS_CHOSEN=1 when the player has chosen what is not built (then also where it does not come by itself), =now when it is
# to be tried whatever became of the last try.
# KYTYPS5_DLSS_SETUP: this is the second time (choose_settings_again), for it has not come about; the value says why (DLSS_WHY). Then this start gets what ran
# before, the size and the output of that too, and the choice stays in the menu file for the next one.
def start_of(key, default): return E.get(key) or (defaults.get(default) if isinstance(defaults, dict) else '') or ''
dlss_built = os.path.isfile(os.path.join(share, 'hlx/dlls/hlx-dlss/helixsr.dll'))
try:
    with open(os.path.join(share, 'hlx', 'dlls', 'hlx-dlss', 'helixsr_setup.json'), encoding='utf-8', errors='replace') as f:
        hlx_vk_built = '"vulkan": true' in f.read()
except OSError: hlx_vk_built = False
hlx_vk_built = hlx_vk_built and dlss_built
dlss_due = start_of('KYTY_UPSCALER', 'upscaler') == 'hlx_dlss_e' and not dlss_built
dlss_vk_due = (E.get('KYTYPS5_HLX_BACKEND') or E.get('KYTY_HLX_BACKEND')) == 'vulkan' and not hlx_vk_built
if not (dlss_due or dlss_vk_due): dlss_chosen = ''
elif dlss_asked: dlss_chosen = 'now'
else: dlss_chosen = '1' if dlss_due and 'KYTY_UPSCALER' in menu_set or dlss_vk_due and 'KYTY_HLX_BACKEND' in menu_set else ''
out.append('DLSS_CHOSEN=' + dlss_chosen)
# On the PSSR route Kyty picks the upscaler that the player has not chosen, and one in the place of his that cannot run (upscalerPick.h; KYTY_QSSR and
# KYTY_QSSR_PICK). Nobody has chosen one where neither the menu file nor the env file has a KYTY_UPSCALER line; the pick gets none, here or in Kyty. A line
# "game" is a choice, also one from before: the game's own upscaler, for which the route stays closed. The route is asked for by Upscaling mode PS5 Pro, by one of
# Kyty's upscalers where nothing else takes it (_route is True), or by the env file's KYTY_PSSR_BASE, which wins; Kyty sees only that, and picks on each of them.
qssr_on = switch_on('KYTY_QSSR', SWITCHES['KYTY_QSSR'])
qssr_may = qssr_on and switch_on('KYTY_QSSR_STORE', True) and (switch_on('KYTY_QSSR_PSSR', True) or switch_on('KYTY_QSSR_TAA', True)) # (as switches.cpp, QssrNotAllowed)
asked_for = start_of('KYTY_UPSCALER', 'upscaler')
wants_route = _route is not None and (E['KYTY_PSSR_BASE'] == '1' if E.get('KYTY_PSSR_BASE') else
                                      E.get('KYTY_IMAGE_SOURCE') == 'pssr' or (_route and kyty_upscaler(asked_for)))
picks = wants_route and qssr_on and switch_on('KYTY_QSSR_PICK', True) and (not E.get('KYTY_UPSCALER') or E['KYTY_UPSCALER'] in UPSCALER_LABEL and E['KYTY_UPSCALER'] != 'game')
dlss_why, _, dlss_more = E.get('KYTYPS5_DLSS_SETUP', '').partition('|')
if dlss_why and dlss_due and picks:
    fallback('upscaler', UPSCALER_LABEL['hlx_dlss_e'], KYTYS_PICK, dlss_why, waits=True, more=dlss_more)
elif dlss_why and dlss_due:
    runs = next(u for u in (dlss_before, defaults.get('upscaler') if isinstance(defaults, dict) else '', 'game') if u in UPSCALER_LABEL and u != 'hlx_dlss_e')
    fallback('upscaler', UPSCALER_LABEL['hlx_dlss_e'], upscaler_runs(runs), dlss_why, waits=True, more=dlss_more)
    export('KYTY_UPSCALER', runs, force=True)
    user_upscaler = dlss_before
if dlss_why and dlss_vk_due:
    if not dlss_due: fallback('hlx_backend', 'Vulkan', ('d3d12', 'D3D12'), dlss_why, waits=True, more=dlss_more)
    for k in ('KYTYPS5_HLX_BACKEND', 'KYTY_HLX_BACKEND'):
        if E.get(k): export(k, 'd3d12', force=True)
# A choice that another one of the player's is in the way of stays in the menu file and does nothing at this start (I109): the
# Home menu greys it with the reason, so nothing is told here, and it is back once the other choice allows it.
# - PSSR beside the game's own upscaler: the route feeds Kyty's upscalers only.
# - MAKO FG's own program beside the dynamic cadence, or on the route where Kyty's runtime can take its place (a profile gives it
#   depth and motion): Kyty's runtime. Without a profile (_route is True) the program goes with the game's own upscaler only: MAKO FG is off.
# - An output below 4K that only the game's own upscaler takes: at KYTY_VIDEO_OUT_RESOLUTION below.
# Lines of the menu file only: one from the env file is not kept anywhere the player sees it, so what runs instead is told as before.
none_chosen = picks and not E.get('KYTY_UPSCALER')
on_route = wants_route and (picks or kyty_upscaler(asked_for))
if not on_route and not switch_on('KYTY_QSSR_TAA', True): qssr_may = False  # (the other of its two ways is the PSSR path's)
def unused(name, runs, why):
    print('kytyps5-run: %s=%s is kept and not used: %s' % (name, E.get(name), why), file=sys.stderr)
    if runs is not None: export(name, runs, force=True)
if on_route:
    export('KYTY_PSSR_BASE', '1')
elif E.get('KYTY_IMAGE_SOURCE') == 'pssr' and _route is not None:
    unused('KYTY_IMAGE_SOURCE', None, "it goes with Kyty's upscalers")
elif E.get('KYTY_IMAGE_SOURCE') == 'pssr':
    fallback('source', 'PS5 Pro', ('standard', 'PS5'), 'other_version',
             'no PSSR route for %s %s' % (title, version or '?'))
if E.get('KYTY_MAKO_FG_VARIANT') == 'program':
    fg = start_of('KYTY_FRAMEGEN', 'framegen')
    if fg == 'mako' and on_route and _route:
        if 'KYTY_FRAMEGEN' in menu_set: unused('KYTY_FRAMEGEN', 'off', "MAKO FG's own program goes with the game's upscaler here")
    elif 'KYTY_MAKO_FG_VARIANT' in menu_set and (fg == 'mako_dynamic' or (fg == 'mako' and on_route)):
        unused('KYTY_MAKO_FG_VARIANT', 'flow', 'the program has no dynamic cadence' if fg == 'mako_dynamic' else 'the program does not go with PSSR')
_exe = []
def executable():  # the game's eboot.bin (read once, only when needed)
    if not _exe:
        data = b''
        try:
            if game.endswith(('.zar', '.pkg', '.fpkg')):
                data = subprocess.run([E['EMU'], '--zar-cat', game, 'eboot.bin'], capture_output=True, timeout=120).stdout
            else:
                # the app overlay's eboot.bin when the game has one (KYTY_APP0_OVERLAY; --zar-cat does it for a .zar)
                exe = os.path.join(game, 'eboot.bin')
                over = os.path.join(os.path.dirname(game.rstrip('/')), title + '.overlay', 'eboot.bin')
                if (E.get('KYTY_APP0_OVERLAY') or os.environ.get('KYTY_APP0_OVERLAY')) != '0' and os.path.isfile(over):
                    exe = over
                with open(exe, 'rb') as f: data = f.read()
        except (OSError, subprocess.SubprocessError): pass
        _exe.append(data)
    return _exe[0]

# HLX FSR 4 Full (KYTY_UPSCALER=hlx_fsr4_full): HelixSR's full FSR 4.1.2 network, from the release's HelixSR Scaler
# folder (3.4.0 and later: one DLL for every RDNA card, no AMD FSR file next to it), into dlls/hlx-full with its
# hlx_fsr4.ini (DeepReuse; the DLL reads it next to itself). Own release stamp, so a home set up before this unpacks it
# too. An ini the player changed is kept: the release's copy goes there only when there is none or it is the copy a
# previous release put there (hlx_fsr4.ini.release). A release without it: no DLL, Kyty and the plugin do not offer it.
HLX_FULL = 'helixsr-scaler/OptiScaler/custom/HLX FSR 4 Full/ffx/'
def hlx_full_setup(archive, release, dlls):
    stamp = os.path.join(dlls, '.release')
    try:
        if os.path.exists(stamp) and open(stamp).read().strip() == release: return
        with zipfile.ZipFile(archive) as z:
            names = set(z.namelist())
            src = '%s/%samd_fidelityfx_upscaler_dx12.dll' % (release, HLX_FULL)
            if src not in names: return
            os.makedirs(dlls, exist_ok=True)
            dll = os.path.join(dlls, 'amd_fidelityfx_upscaler_dx12.dll')
            with z.open(src) as s, open(dll + '.new', 'wb') as d: shutil.copyfileobj(s, d)
            os.replace(dll + '.new', dll)
            ini_src = '%s/%shlx_fsr4.ini' % (release, HLX_FULL)
            if ini_src in names:
                ini, shipped = os.path.join(dlls, 'hlx_fsr4.ini'), os.path.join(dlls, 'hlx_fsr4.ini.release')
                new = z.read(ini_src)
                if not os.path.exists(ini) or (os.path.exists(shipped) and filecmp.cmp(ini, shipped, False)):
                    with open(ini + '.new', 'wb') as d: d.write(new)
                    os.replace(ini + '.new', ini)
                else:
                    print('kytyps5-run: HLX FSR 4 Full keeps your %s' % ini, file=sys.stderr)
                with open(shipped + '.new', 'wb') as d: d.write(new)
                os.replace(shipped + '.new', shipped)
        with open(stamp, 'w') as f: f.write(release + '\n')
    except (OSError, KeyError, zipfile.BadZipFile) as e:
        print('kytyps5-run: HLX FSR 4 Full not set up (%s); HLX FSR 4 stays available' % e, file=sys.stderr)

# HelixSR's frame generation (KYTY_FRAMEGEN=helixsr, helixsr_dynamic): its library and settings file out of the same release, into dlls/hlx-fg, as HLX FSR 4 Full's
# above: a settings file the player changed is kept. A release without it: no library, and Kyty does not offer it.
HLX_FG = 'helixsr-scaler/OptiScaler/custom/HelixSR-FG/dlssg/'
def hlx_replace(path, data):
    with open(path + '.new', 'wb') as f: f.write(data)
    os.replace(path + '.new', path)
def hlx_fg_setup(archive, release, dlls):
    stamp, dll, ini = (os.path.join(dlls, f) for f in ('.release', 'nvngx_dlssg.dll', 'helixsr.ini'))
    try:
        if os.path.exists(stamp) and open(stamp).read().strip() == release and os.path.exists(dll): return
        with zipfile.ZipFile(archive) as z:
            names = set(z.namelist())
            src, ini_src = ('%s/%s%s' % (release, HLX_FG, f) for f in ('nvngx_dlssg.dll', 'helixsr.ini'))
            if src not in names:
                if os.path.exists(dll): os.remove(dll)
                return
            os.makedirs(dlls, exist_ok=True)
            hlx_replace(dll, z.read(src))
            if ini_src in names:
                shipped, new = ini + '.release', z.read(ini_src)
                if not os.path.exists(ini) or (os.path.exists(shipped) and filecmp.cmp(ini, shipped, False)): hlx_replace(ini, new)
                else: print('kytyps5-run: HelixSR FG keeps your %s' % ini, file=sys.stderr)
                hlx_replace(shipped, new)
        hlx_replace(stamp, (release + '\n').encode())
    except (OSError, KeyError, zipfile.BadZipFile) as e:
        print("kytyps5-run: HelixSR's frame generation not set up (%s)" % e, file=sys.stderr)

# The same library with the setting that makes its pictures at the frame's size (KYTY_HELIXSR_FG_SIZE=full): it reads helixsr.ini next to itself, so it has a
# folder of its own, made of the first one at every start. QuickFlow is not in HelixSR's own list of settings: Kyty checks the size that comes of it.
def hlx_fg_full_setup(half, full):
    library = os.path.join(full, 'nvngx_dlssg.dll')
    try:
        if not os.path.exists(os.path.join(half, 'nvngx_dlssg.dll')):
            if os.path.exists(library): os.remove(library)
            return
        with open(os.path.join(half, 'nvngx_dlssg.dll'), 'rb') as f: data = f.read()
        try:
            with open(os.path.join(half, 'helixsr.ini'), encoding='utf-8-sig', errors='replace') as f: lines = f.read().splitlines()
        except FileNotFoundError: lines = []
        lines = [l for l in lines if l.partition('=')[0].strip().lower() != 'quickflow']
        section = next((i for i, l in enumerate(lines) if l.strip().lower().startswith('[dlssframegeneration]')), None)
        if section is None: lines.append('[DlssFrameGeneration]'); section = len(lines) - 1
        lines.insert(section + 1, 'QuickFlow = best')
        os.makedirs(full, exist_ok=True)
        for path, new in ((os.path.join(full, 'helixsr.ini'), ('\n'.join(lines) + '\n').encode('utf-8')), (library, data)):
            if os.path.exists(path):
                with open(path, 'rb') as f:
                    if f.read() == new: continue
            hlx_replace(path, new)
    except OSError as e:
        print("kytyps5-run: HelixSR's frame generation at full size not set up (%s)" % e, file=sys.stderr)

# HLX home: the helper, the FSR 4 DLL out of the HelixSR release, Proton 11.0.
hlx_why = []  # (why hlx_setup failed, for the fallback line)
def hlx_setup():
    if E.get('KYTY_HLX_HOME'):
        if not os.path.isfile(os.path.join(E['KYTY_HLX_HOME'], 'helper/hlx_server.exe.so')):
            hlx_why[:] = [('no HLX helper in KYTY_HLX_HOME', 'missing:hlx_helper')]
            return False
        if not os.access(os.path.join(E.get('KYTY_HLX_PROTON') or '/nonexistent', 'bin/wine'), os.X_OK):
            hlx_why[:] = [('KYTY_HLX_HOME is set without a usable KYTY_HLX_PROTON', 'missing:proton')]
            return False
        return True
    helper = os.path.join(here, 'hlx')
    # The AppImage's copy next to this script, or the helixsr package's.
    zips = sorted(glob.glob(os.path.join(here, 'helixsr/HelixSR-*.zip'))) or sorted(glob.glob('/usr/share/helixsr/HelixSR-*.zip'))
    protons = [E.get('KYTY_HLX_PROTON', ''), '/usr/share/steam/compatibilitytools.d/proton-cachyos-native-bc250/files',
               os.path.expanduser('~/.local/share/Steam/steamapps/common/Proton 11.0/files')]
    proton = next((p for p in protons if p and os.access(os.path.join(p, 'bin/wine'), os.X_OK)), None)
    if not (os.path.isfile(os.path.join(helper, 'hlx_server.exe.so')) and zips and proton):
        hlx_why[:] = [('no HLX helper (hlx/hlx_server.exe.so)', 'missing:hlx_helper') if not os.path.isfile(os.path.join(helper, 'hlx_server.exe.so'))
                      else ('no HelixSR release (HelixSR-*.zip)', 'missing:helixsr') if not zips else ('no Proton 11.0', 'missing:proton')]
        return False
    home = os.path.join(share, 'hlx')
    release = os.path.basename(zips[-1])[:-4]
    dlls = os.path.join(home, 'dlls/hlx')
    stamp = os.path.join(dlls, '.release')
    try:
        os.makedirs(dlls, exist_ok=True)
        for d in ('logs/ngx', 'cache/hlx-game/vkd3d', 'cache/hlx-game/mesa'):
            os.makedirs(os.path.join(home, d), exist_ok=True)
        link = os.path.join(home, 'helper')
        if os.path.realpath(link) != os.path.realpath(helper):
            if os.path.islink(link) or os.path.isfile(link): os.remove(link)
            elif os.path.isdir(link): shutil.rmtree(link)
            os.symlink(helper, link)
        current = open(stamp).read().strip() if os.path.exists(stamp) else ''
        if current != release:
            with zipfile.ZipFile(zips[-1]) as z:
                for member in ('HLX-FSR4/amd_fidelityfx_upscaler_dx12.dll', 'HLX-FSR4/HLX-FSR4-built.txt'):
                    with z.open('%s/%s' % (release, member)) as src, open(os.path.join(dlls, os.path.basename(member)) + '.new', 'wb') as dst:
                        shutil.copyfileobj(src, dst)
                    os.replace(os.path.join(dlls, os.path.basename(member)) + '.new', os.path.join(dlls, os.path.basename(member)))
            with open(stamp, 'w') as f: f.write(release + '\n')
    except (OSError, KeyError, zipfile.BadZipFile) as e:
        print('kytyps5-run: HLX could not be set up (%s); games keep their own upscaler' % e, file=sys.stderr)
        hlx_why[:] = [('HLX could not be set up (%s)' % e, 'missing:hlx_helper')]
        return False
    hlx_full_setup(zips[-1], release, os.path.join(home, 'dlls/hlx-full'))
    hlx_fg_setup(zips[-1], release, os.path.join(home, 'dlls/hlx-fg'))
    hlx_fg_full_setup(os.path.join(home, 'dlls/hlx-fg'), os.path.join(home, 'dlls/hlx-fg-full'))
    # The helper's Wine prefix, made once before the game starts: Kyty waits 40 s for the helper, less than a first
    # prefix takes beside a loading game.
    prefix = os.path.join(home, 'wine-prefix')
    if not os.path.isfile(os.path.join(prefix, 'system.reg')):
        env = {k: v for k, v in E.items() if not k.startswith('WINE')}
        env.update(WINEPREFIX=prefix, WINEDEBUG='-all', ENABLE_GAMESCOPE_WSI='0', DISPLAY='')
        try:
            subprocess.run([os.path.join(proton, 'bin/wine'), 'wineboot', '-u'], env=env, timeout=300,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        except (OSError, subprocess.SubprocessError) as e:
            print('kytyps5-run: the HLX Wine prefix could not be made (%s)' % e, file=sys.stderr)
    # Proton's D3D12 (vkd3d-proton) and DXGI (DXVK), which Kyty asks for as native DLLs: plain wine leaves Wine's
    # placeholders in a new prefix (Proton's own script copies these; the helper exits without them).
    system32 = os.path.join(prefix, 'drive_c/windows/system32')
    for sub, name in (('vkd3d-proton', 'd3d12.dll'), ('vkd3d-proton', 'd3d12core.dll'), ('dxvk', 'dxgi.dll')):
        src = os.path.join(proton, 'lib/wine', sub, 'x86_64-windows', name)
        dst = os.path.join(system32, name)
        try:
            if os.path.isdir(system32) and os.path.isfile(src) and not (os.path.isfile(dst) and filecmp.cmp(src, dst, False)):
                shutil.copyfile(src, dst + '.new'); os.replace(dst + '.new', dst)
        except OSError as e:
            print('kytyps5-run: %s not copied into the HLX prefix (%s)' % (name, e), file=sys.stderr)
    export('KYTY_HLX_HOME', home, force=True)
    export('KYTY_HLX_PROTON', proton, force=True)
    return True

# HLX FSR 4's skip list. HelixSR tries its prebuilt shader sets ("tiers") in order; when the game ends while one is being
# built, the next start leaves that tier out for good: HLX_FSR_skip.txt next to its DLL, a line "tier <n> d3d12core
# <bytes>" each, <bytes> the size of the d3d12core.dll (vkd3d-proton) it ran on (HelixSR 3.4.1 README: "delete that file
# to try it again"). A tier 0 left out costs PPSA38500 5.0 -> 10.4 ms a frame (tier 1, 1440p -> 4K). The DLL HLX loads is the
# prefix's system32 copy (above, from Proton). KYTY_HLX_SKIP_GUARD=1 (default off): lines for another d3d12core.dll (a
# vkd3d-proton since replaced, which builds everything anew) are dropped, the file kept first as
# HLX_FSR_skip.txt.bak-<date> (the last 3 kept); lines for the current one stay (HelixSR wrote them after a real failure),
# as do lines of another form. Either way, a skip list left afterwards is named in the log. HLX FSR 4 Full has none.
# A line for the current d3d12core.dll gets one more try (hlx_skip_retry; KYTY_HLX_SKIP_RETRY=0: none).
#
# HelixSR cannot tell a tier that fails to build from a game ended from outside while it was building (stopped from Steam
# or the Home menu, a test run's time limit, the kernel's out-of-memory killer, a Kyty crash): either leaves the tier out
# for good. On 2026-12-12 the BC-250 got "tier 0, tier 8" for its current d3d12core.dll twice in a day, and tier 0 built
# and ran each time the file was moved aside. A line for the current d3d12core.dll seen for the
# first time is dropped (the file kept first as HLX_FSR_skip.txt.bak-<date>, as above) and noted in HLX_FSR_skip.kyty
# next to it; if HelixSR writes the same line again, it stays. A note goes when HLX_FSR.log (the last load's) names that
# tier active, or when the d3d12core.dll changes; at most 32 notes. A tier that really fails is thus built, and fails,
# once more before it is left out.
def hlx_skip_retry(home, skip, note, current, read, entry):
    try: tried = {e for e in map(entry, read(note)) if e and e[1] == current}
    except OSError: tried = set()
    ran = None  # the tier the last load ran, from HelixSR's log ("own runtime active: <set> (tier <n>)")
    try:
        with open(os.path.join(home, 'dlls/hlx/HLX_FSR.log'), 'rb') as f:
            f.seek(0, 2); f.seek(max(0, f.tell() - (1 << 16)))
            log = f.read().decode('utf-8', 'replace')
        log = log[log.rfind('HLX-FSR-4 loaded'):]  # the last load's part (rfind -1: the whole tail)
        at = log.rfind('own runtime active: ')
        if at >= 0:
            t = log[at:].split('\n', 1)[0].partition('(tier ')[2].partition(')')[0]
            if t.isdigit(): ran = int(t)
    except OSError: pass
    if ran is not None: tried.discard((ran, current))
    lines = read() if os.path.isfile(skip) else []
    mine = [l for l in lines if entry(l) and entry(l)[1] == current]
    fresh = [l for l in mine if entry(l) not in tried]
    kept = sorted({entry(l)[0] for l in mine if entry(l) in tried})
    if fresh:
        bak = skip + time.strftime('.bak-%Y%m%d-%H%M%S')
        if not os.path.exists(bak): shutil.copy2(skip, bak)
        for old in sorted(glob.glob(glob.escape(skip) + '.bak-' + '[0-9]' * 8 + '-' + '[0-9]' * 6))[:-3]: os.remove(old)
        rest = [l for l in lines if l not in fresh]
        if any(l.strip() for l in rest):
            with open(skip + '.new', 'w', encoding='utf-8') as f: f.write(''.join(l + '\n' for l in rest))
            os.replace(skip + '.new', skip)
        else:
            os.remove(skip)
        tried |= {entry(l) for l in fresh}
        print('kytyps5-run: HLX FSR 4 skip list: tier %s given one more try (d3d12core %d; KYTY_HLX_SKIP_RETRY), '
              'the file was kept as %s' % (', '.join(str(t) for t in sorted({entry(l)[0] for l in fresh})), current,
                                           os.path.basename(bak)), file=sys.stderr)
    if kept:
        print('kytyps5-run: HLX FSR 4 skip list: tier %s written again after one more try, left out (KYTY_HLX_SKIP_RETRY)'
              % ', '.join(map(str, kept)), file=sys.stderr)
    if tried:
        with open(note + '.new', 'w', encoding='utf-8') as f:
            f.write(''.join('tier %d d3d12core %d\n' % e for e in sorted(tried)[:32]))
        os.replace(note + '.new', note)
    elif os.path.isfile(note):
        os.remove(note)

def hlx_skip_guard(home):
    skip = os.path.join(home, 'dlls/hlx/HLX_FSR_skip.txt')
    note = os.path.join(home, 'dlls/hlx/HLX_FSR_skip.kyty')
    retry = E.get('KYTY_HLX_SKIP_RETRY') != '0'
    if not os.path.isfile(skip) and not (retry and os.path.isfile(note)): return
    try: current = os.path.getsize(os.path.join(home, 'wine-prefix/drive_c/windows/system32/d3d12core.dll'))
    except OSError: current = None
    def read(path=skip):
        with open(path, encoding='utf-8', errors='replace') as f: return f.read(1 << 16).splitlines()
    def entry(line):  # (tier, d3d12core bytes), or None for a line of another form
        p = line.split()
        return (int(p[1]), int(p[3])) if len(p) == 4 and p[0] == 'tier' and p[2] == 'd3d12core' and p[1].isdigit() and p[3].isdigit() else None
    if retry and current is not None:
        try: hlx_skip_retry(home, skip, note, current, read, entry)
        except OSError as e: print('kytyps5-run: HLX FSR 4 skip list not retried (%s)' % e, file=sys.stderr)
    if not os.path.isfile(skip): return
    try:
        lines = read()
        if E.get('KYTY_HLX_SKIP_GUARD') == '1' and current is not None:
            keep = [l for l in lines if (entry(l) or (0, current))[1] == current]
            if len(keep) != len(lines):
                bak = skip + time.strftime('.bak-%Y%m%d-%H%M%S')
                if not os.path.exists(bak): shutil.copy2(skip, bak)  # one made this second (hlx_skip_retry) holds the original
                for old in sorted(glob.glob(glob.escape(skip) + '.bak-' + '[0-9]' * 8 + '-' + '[0-9]' * 6))[:-3]: os.remove(old)
                gone = sorted({entry(l)[0] for l in lines if l not in keep})
                if any(l.strip() for l in keep):
                    with open(skip + '.new', 'w', encoding='utf-8') as f: f.write(''.join(l + '\n' for l in keep))
                    os.replace(skip + '.new', skip)
                else:
                    os.remove(skip)
                print('kytyps5-run: HLX FSR 4 skip list: tier %s dropped, written for another d3d12core.dll than this one (%d bytes); '
                      'the file was kept as %s (KYTY_HLX_SKIP_GUARD)' % (', '.join(map(str, gone)), current, os.path.basename(bak)), file=sys.stderr)
        if not os.path.isfile(skip): return
        found = [e for e in map(entry, read()) if e]
    except OSError as e:
        print('kytyps5-run: HLX FSR 4 skip list %s not read (%s)' % (skip, e), file=sys.stderr)
        return
    tiers = sorted({t for t, _ in found})
    stale = sorted({t for t, b in found if current is not None and b != current})
    print('kytyps5-run: HLX FSR 4 skips tier %s (HLX_FSR_skip.txt; d3d12core %s, this one %s)%s: Decky\'s "Try the fast version again" (Flags), or deleting '
          'the file, lets it try them again' % (', '.join(map(str, tiers)) or 'none',
                                                 ', '.join(map(str, sorted({b for _, b in found}))) or '?', current if current is not None else '?',
                                                 '; tier %s for another d3d12core.dll (KYTY_HLX_SKIP_GUARD=1 drops those)' % ', '.join(map(str, stale))
                                                 if stale else ''), file=sys.stderr)

# A shipped calibration (`cal`, need not exist) beside the copy of its profile. Kyty writes what it measures itself to the
# same file, so <file>.shipped holds the SHA-256 of the shipped one that was put there: another shipped one takes its
# place (the old file is kept as .old), one that Kyty has measured since stays. One without that note (an older run
# script put it there, or Kyty measured it before one was shipped) gives way once.
def follow_calibration(cal, dest):
    def sha(path):
        try:
            with open(path, 'rb') as f: return hashlib.sha256(f.read()).hexdigest()
        except FileNotFoundError: return ''
    note = dest + '.shipped'
    try:
        with open(note, encoding='ascii', errors='replace') as f: put = f.read(100).strip()
    except FileNotFoundError: put = ''
    new, now = sha(cal), sha(dest)
    if not new:
        if put and now == put:  # (taken back: Kyty measures again)
            os.replace(dest, dest + '.old')
            print('kytyps5-run: %s is no longer shipped: Kyty measures for itself, the old one is %s.old' % (dest, os.path.basename(dest)), file=sys.stderr)
        if put: os.remove(note)
        return
    if now and new == put: return
    if now != new:
        if now:
            os.replace(dest, dest + '.old')
            print('kytyps5-run: %s was not from the shipped calibration: renewed, the old one is %s.old' % (dest, os.path.basename(dest)), file=sys.stderr)
        shutil.copy2(cal, dest + '.new')
        os.replace(dest + '.new', dest)
    with open(note + '.new', 'w') as f: f.write(new + '\n')
    os.replace(note + '.new', note)


shipped = None
if not E.get('KYTY_UPSCALER_PROFILE'):
    found = []
    for d in profile_dirs:
        for path in sorted(glob.glob(os.path.join(d, '*.json'))):
            if path.endswith(('.calibration.json', '.runtime.json', '.pssr.json')): continue
            prof = load(path)
            g = prof.get('game') if isinstance(prof, dict) and prof.get('schema') == 'kyty-upscaler-profile' else None
            if not isinstance(g, dict) or g.get('version') != version: continue
            if title != g.get('title_id') and title not in (g.get('title_ids') or []): continue
            found.append((path, g.get('sha256', '')))
        if found: break
    if found:
        if len(found) > 1:
            sha = hashlib.sha256(executable()).hexdigest()
            found.sort(key=lambda f: f[1] != sha)
        path = found[0][0]
        store = os.path.join(config, 'upscaler-profiles/tested')  # apart from the scanner's own profiles
        try:
            os.makedirs(store, exist_ok=True)
            dest = os.path.join(store, os.path.basename(path))
            # By content: a deploy that keeps old file times must not leave the profile of an older Kyty there. A copy that
            # differs is kept as .old, in case it was edited (one's own profile belongs in KYTY_UPSCALER_PROFILE, env file).
            if not os.path.exists(dest) or not filecmp.cmp(path, dest, shallow=False):
                if os.path.exists(dest):
                    os.replace(dest, dest + '.old')
                    print('kytyps5-run: %s was not the shipped profile: renewed, the old one is %s.old' % (dest, os.path.basename(dest)), file=sys.stderr)
                shutil.copy2(path, dest)
            follow_calibration(path[:-5] + '.calibration.json', dest[:-5] + '.calibration.json')
            export('KYTY_UPSCALER_PROFILE', dest, force=True)
            shipped = path
        except OSError as e:
            print('kytyps5-run: profile %s not copied (%s)' % (path, e), file=sys.stderr)

# A kernel without the BC-250 page-table patches (a stock distro kernel; their marker is amdgpu's bc250_va_defer_tlb_flush)
# takes no AMDGPU_VM_EXPLICIT_SYNC on mappings. Deferred page-table updates and streamed DCBs count on it:
# without it the GPU reads pages whose updates are still pending (page faults) or the stream stalls, exit 70 (#22).
# Set here, before title-defaults, so they lose to nothing but the env file.
stock_kernel = os.path.isdir('/sys/module/amdgpu/parameters') and not os.path.exists('/sys/module/amdgpu/parameters/bc250_va_defer_tlb_flush')
if stock_kernel:
    print('kytyps5-run: this kernel has no BC-250 page-table patches; mapping calls wait for their updates and DCBs are not streamed '
          '(KYTY_NATIVE_GPU_VA_DEFER=0, KYTY_NATIVE_GPU_CHUNK=off; the env file overrides them)', file=sys.stderr)
    for k, v in (('KYTY_NATIVE_GPU_VA_DEFER', '0'), ('KYTY_NATIVE_GPU_CHUNK', 'off')): export(k, v)

if isinstance(defaults, dict):
    for k, v in (defaults.get('env') or {}).items(): export(k, v, over_empty=False)
    # env_16cpu: only on a host with 16 or more CPUs for Kyty (an 8-core BC-250). A layout that keeps CPUs for Kyty's own
    # threads leaves a 6-core board (12 CPUs) too few for the game; those boards keep Kyty's default.
    try: ncpu = len(os.sched_getaffinity(0))
    except OSError: ncpu = os.cpu_count() or 0
    if ncpu >= 16:
        for k, v in (defaults.get('env_16cpu') or {}).items(): export(k, v, over_empty=False)
    elif defaults.get('env_16cpu'):
        print('kytyps5-run: %d CPUs, title defaults for 16 CPUs left out (%s)' % (ncpu, ', '.join(defaults['env_16cpu'])), file=sys.stderr)
    # env_stock_kernel: only on a kernel without the BC-250 page-table patches (stock_kernel above), where DCBs are not
    # streamed; e.g. fixed-size chunks for a title whose compute waits behind whole graphics buffers there.
    if stock_kernel:
        for k, v in (defaults.get('env_stock_kernel') or {}).items(): export(k, v)
    # A title with a PSSR route (pssr_route above) runs Kyty's upscalers on it without a profile: the helper is set up
    # there too.
    if E.get('KYTY_UPSCALER_PROFILE') or _route is not None:
        up = defaults.get('upscaler', '')
        hlx_ok = hlx_setup()  # also when the game starts with its own: the menu can switch to HLX during play
        # (not set up: the menu greys HLX with the reason, catalog missing:hlx_helper / missing:helixsr / missing:proton)
        export('KYTY_HLX_MISSING', '' if hlx_ok else (hlx_why or [('', 'missing:hlx_helper')])[0][1], force=True)
        if none_chosen: up = ''  # (a title's default is no choice of the player's)
        if E.get('KYTY_UPSCALER', up).startswith('hlx_') and not hlx_ok and not picks:
            asked = E.get('KYTY_UPSCALER', up)
            detail, code = (hlx_why or [('HLX is not set up', '')])[0]
            fallback('upscaler', UPSCALER_LABEL.get(asked, asked), upscaler_runs('game'), *(('no_proton', detail) if code == 'missing:proton' else ('files_missing', detail)))
            up = 'game'; E['KYTY_UPSCALER'] = 'game'; out.append('export KYTY_UPSCALER=game')
        if up: export('KYTY_UPSCALER', up)
        # A tested title's preset and output are those of Kyty's upscalers (HLX or FSR 3.1; the menu's choice sticks, and
        # they apply from the next start): with the game's own upscaler, the default, the game keeps its own resolution,
        # also where the profile maps its resolution controller (ApplyLevel would otherwise fix the preset's render size
        # under the game's TAA).
        if picks or kyty_upscaler(E.get('KYTY_UPSCALER', 'game')):
            if defaults.get('upscale_preset'): export('KYTY_UPSCALE_PRESET', defaults['upscale_preset'])
            # The PSSR route's own output ("upscale_output_pssr"; PPSA38500: 1440p, HLX's cost at 4K is the larger part of
            # its frame there). Without a player's line only: the menu's and Decky's 4K is the line 2160.
            if E.get('KYTY_PSSR_BASE') == '1' and defaults.get('upscale_output_pssr'):
                export('KYTY_UPSCALE_OUTPUT', str(defaults['upscale_output_pssr']).split('x')[-1])
            if defaults.get('upscale_output'): export('KYTY_UPSCALE_OUTPUT', str(defaults['upscale_output']).split('x')[-1])
        if defaults.get('framegen'): export('KYTY_FRAMEGEN', defaults['framegen'])
        if E.get('KYTY_FRAMEGEN', 'off') != 'off':
            for k, v in (defaults.get('env_framegen') or {}).items(): export(k, v, over_empty=False)
    if defaults.get('present') in ('Fifo', 'Mailbox', 'Immediate') and E.get('PRESENT_SET') == '0':
        out.append('PRESENT_ARGS=(--present-mode %s)' % defaults['present'])

# $CONFIG/env-default: values for every game (the Decky plugin's flag manager writes it; NAME=VALUE a line, # starts a
# comment). Below everything else: the game's env file, the in-game menu and the title's defaults win over it. The names
# this script decides itself (upscaler, frame generation, flip rate, profiles) are not taken from it.
OWN = {'KYTY_UPSCALER', 'KYTY_UPSCALE_PRESET', 'KYTY_UPSCALE_OUTPUT', 'KYTY_UPSCALER_PROFILE', 'KYTY_FRAMEGEN', 'KYTY_FLIP_RATE',
       'KYTY_MENU_SETTINGS', 'KYTY_RENDER_PRESET_PATCH', 'KYTY_RENDER_RESOLUTION', 'KYTYPS5_TRINITY'}
# The Home menu's rows for every game (Console tab: Pause in menu, Headphones) write env-default too. A value this game
# already has here (its env file) wins: Kyty is told which, and greys those rows.
EVERY_GAME = ('KYTY_MENU_PAUSE', 'KYTY_AUDIO_HEADPHONES', 'KYTY_OVERLAY_LEVEL', 'KYTY_OVERLAY_SCALE', 'KYTY_OVERLAY_POSITION', 'KYTY_OVERLAY_POSITION_VR', 'KYTY_OVERLAY_POSITION_VR_PAD', 'KYTY_OVERLAY_LEVEL_VR', 'KYTY_OVERLAY_SCALE_VR')
export('KYTY_EVERY_GAME_OVERRIDDEN', ','.join(k for k in EVERY_GAME if E.get(k)), force=True)
try:
    with open(os.path.join(config, 'env-default'), encoding='utf-8', errors='replace') as f:
        for line in f.read(1 << 20).splitlines():
            k, eq, v = line.split('#', 1)[0].strip().partition('=')
            if eq and k.isidentifier() and k.isascii() and k not in OWN: export(name_now(k), v.strip(), over_empty=k in EVERY_GAME)
            elif eq and k in OWN:
                print('kytyps5-run: env-default %s not taken (this script decides it: the env file or the menu sets it)' % k, file=sys.stderr)
except OSError: pass
# HLX FSR 4's skip list (hlx_skip_guard): after env-default, which may hold KYTY_HLX_SKIP_GUARD; before the helper starts.
if E.get('KYTY_HLX_HOME'): hlx_skip_guard(E['KYTY_HLX_HOME'])

# HDR: the composite HLX hands its output to is the profile's SDR one (upscale_composite); a title's HDR output
# pass is another shader. Without one in the profile (upscale_composite.hdr) the game keeps its own TAA and size.
taa = (((load(shipped) or {}).get('runtime') or {}).get('taa') or {}) if shipped else {}
comp = taa.get('upscale_composite') or {}
if E.get('HDR') == '--hdr' and comp and not comp.get('hdr') and not kyty_upscaler(user_upscaler) \
        and kyty_upscaler(E.get('KYTY_UPSCALER', 'game')):
    asked = E.get('KYTY_UPSCALER', 'game')
    fallback('upscaler', UPSCALER_LABEL.get(asked, asked), upscaler_runs('game'), 'only_sdr',
             "HDR output, and the game's profile has no HDR composite")
    export('KYTY_UPSCALER', 'game', force=True)
# Render presets: the shipped profile's patch for the preset, applied once at boot. With an HLX upscaler: the preset in
# effect (env file, menu file or title-defaults; quality when none of the three). With the game's own TAA: only a
# preset the player chose (user_preset: env file or menu file), never title-defaults' (PPSA38500's "performance" is
# meant for HLX); without one the game keeps its own render size (PPSA38500: 2560x1440).
# KYTY_RENDER_PRESET_PLAYER=1 tells Kyty the patched size is the player's, so it holds for either upscaler (no
# "restart for the native resolution" notice when the upscaler is switched in the menu).
# The presets fix the render size: all six of nativeUpscaler.cpp's, as the profile ships a patch for each (one it does
# not ship leaves the game's own size). PPSA38500 at its 4K output: dlaa asks for more than its own render-memory budget
# and the game asserts at start (measured 2026-12-11); shipped at the user's choice, for an output below 4K once that
# reaches the title. ultra_quality's patch raises that budget (728 -> 896 MiB) and runs.
fixed = ('dlaa', 'ultra_quality', 'quality', 'balanced', 'performance', 'ultra_performance')
hlx_run = picks or kyty_upscaler(E.get('KYTY_UPSCALER', 'game'))  # (HLX or FSR 3.1: Kyty's upscaler at the composite; or the one that Kyty picks)
# With the game's own TAA, a Render resolution line in the menu file decides the render size (Kyty's live render scale
# starts at it): a render preset the menu file also holds (the preset row's, which shows with HLX) is for HLX then.
if not hlx_run and 'KYTY_RENDER_RESOLUTION' in menu_set and 'KYTY_UPSCALE_PRESET' in menu_set and user_preset:
    print('kytyps5-run: render preset %s from the menu file left for HLX: the Render resolution choice (%s) decides with the '
          'game\'s TAA' % (user_preset, E['KYTY_RENDER_RESOLUTION']), file=sys.stderr)
    user_preset = ''
# With Kyty's upscalers (HLX, FSR 3.1) the render size is the startup preset patch's (which also opens the composite
# route, nativeUpscaler.cpp StartupSized; the live render scale applies a choice at start only with the game's TAA,
# runtimeLinker.cpp). A Render resolution line (menu file or env file) picks that preset (gaps.md G39): game = the
# game's own size (the preset of its height), fixed:<H> = the largest preset not above H (the smallest when none is),
# scale:<N> (a menu file from before the table of heights) = the height of the table nearest to N % of the game's own, then the same. The env file's KYTY_UPSCALE_PRESET still wins; one from the
# menu file or title-defaults gives way. A title whose own height is not known here takes fixed:<H> only.
PRESET_HEIGHTS = {'dlaa': 2160, 'ultra_quality': 1656, 'quality': 1440, 'balanced': 1296, 'performance': 1080,
                  'ultra_performance': 720}  # (beta/image-options.json preset_heights; the Decky tests compare them)
# What the profile says of the title's presets (beta/title-profiles/README.md, taa.startup_render_presets).
rp = (taa.get('startup_render_presets') or {}) if shipped else {}
own_h = rp['game_lines'] if isinstance(rp.get('game_lines'), int) else 0  # the game's own render height at the 4K output (0: not known)
export('KYTY_MENU_GAME_LINES', str(own_h) if own_h else '', force=True)


RENDER_HEIGHTS = (2160, 1800, 1656, 1440, 1296, 1152, 1080, 1008, 936, 864, 720)  # (loader/renderResolution.h kFixedHeights; the Decky tests compare them)


def rr_height(own_h, percent):  # the nearest, and of two as near the larger one (renderResolution.h NearestHeight)
    lines = own_h * percent / 100
    return min(RENDER_HEIGHTS, key=lambda h: (abs(h - lines), -h)) if lines > 0 else 0


def rr_preset(value, own_h, offered):
    v = (value or '').split(',')[0].strip().lower()
    kind, _, n = v.partition(':')
    try:
        h = own_h if kind == 'game' else int(n) if kind == 'fixed' else rr_height(own_h, int(n)) if kind == 'scale' else 0
    except ValueError:
        h = 0
    offered = [p for p in offered if p in PRESET_HEIGHTS]
    if h <= 0 or not offered: return ''
    below = [p for p in offered if PRESET_HEIGHTS[p] <= h]
    return max(below, key=PRESET_HEIGHTS.get) if below else min(offered, key=PRESET_HEIGHTS.get)


offered = [p for p in fixed if rp.get('patch') and os.path.isfile(os.path.join(os.path.dirname(shipped), rp['patch'].replace('<preset>', p)))]
OWN_SIZE = "the game's size"
asked_size = ''  # the choice in the player's words, where it is no fixed size
has_preset = True  # ... and a preset stands for it
if shipped and hlx_run and not env_preset and not E.get('KYTY_RENDER_PRESET_PATCH') and E.get('KYTY_RENDER_RESOLUTION'):
    p = rr_preset(E['KYTY_RENDER_RESOLUTION'], own_h, offered)
    kind, _, n = E['KYTY_RENDER_RESOLUTION'].split(',')[0].strip().lower().partition(':')
    asked_size = OWN_SIZE if kind == 'game' else ('%dp' % rr_height(own_h, int(n)) if own_h else 'Scale %s %%' % n) if kind == 'scale' and n.isdigit() else ''
    has_preset = bool(p)
    if p:
        print('kytyps5-run: render preset %s from the Render resolution choice %s (%s; %dp)' % (p, E['KYTY_RENDER_RESOLUTION'],
              E.get('KYTY_UPSCALER') or KYTYS_PICK[1], PRESET_HEIGHTS[p]), file=sys.stderr)
        export('KYTY_UPSCALE_PRESET', p, force=True)
        user_preset = p  # (the player's choice: KYTY_RENDER_PRESET_PLAYER below)
if shipped and rp.get('patch') and not E.get('KYTY_RENDER_PRESET_PATCH') and (hlx_run or user_preset in fixed):
    preset = E.get('KYTY_UPSCALE_PRESET', '') if hlx_run else user_preset
    if preset == 'dynamic' and hlx_run:
        preset = rr_preset('game', own_h, offered)
        asked_size, has_preset = asked_size or OWN_SIZE, bool(preset)
    if preset not in fixed: preset = 'quality'
    patch = os.path.join(os.path.dirname(shipped), rp['patch'].replace('<preset>', preset))
    # KYTY_RENDER_PRESET_SCALED=1 (env file; off by default): with HLX at an output below 4K (KYTY_UPSCALE_OUTPUT, one of
    # KYTY_OUTPUTS), the preset renders at its size for that output instead of for 4K (quality at 1440: 1664x936, not 2560x1440), where the
    # profile names a generator for its plans (PPSA38500: dmorazasanchez's, his fork 7cd7f8f1e; at 2160 it writes the shipped
    # plans' bytes). It writes into $CONFIG/render-presets (one file per preset and height, rewritten); Kyty reads its
    # render_preset_reference_height (picture/titles/startPlan.h). A render size above the game's own, for which it plans its render
    # memory (dlaa at 1800), keeps the shipped plan, as without the switch.
    out_req = E.get('KYTY_UPSCALE_OUTPUT', '').lower().removesuffix('p')
    gen = os.path.join(os.path.dirname(shipped), os.path.basename(str(rp.get('generator') or '')))
    if E.get('KYTY_RENDER_PRESET_SCALED') == '1' and hlx_run and out_req in KYTY_OUTPUTS and patch and own_h and os.path.isfile(gen):
        dest = os.path.join(config, 'render-presets', os.path.basename(rp['patch']).replace('<preset>', '%s-%sp' % (preset, out_req)))
        try:
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            sizes = subprocess.run([sys.executable, '-I', gen, preset, out_req, dest, '--version=' + version], capture_output=True, text=True,
                                   timeout=30, check=True).stdout.split()
            rw, rh = (int(v) for v in sizes[0].split('x'))
            if rh <= own_h:
                patch = dest
                export('KYTY_RENDER_PRESET_SCALED', '1', force=True)
                print('kytyps5-run: render preset %s at %dx%d for HLX output %sp (KYTY_RENDER_PRESET_SCALED)' % (preset, rw, rh, out_req),
                      file=sys.stderr)
            else:
                print('kytyps5-run: %s at output %sp renders %dx%d, above the %dp the game plans its memory for: the shipped plan stays'
                      % (preset, out_req, rw, rh, own_h), file=sys.stderr)
        except (OSError, ValueError, IndexError, subprocess.SubprocessError) as e:
            fallback('render', 'the size for %sp output' % out_req, ('', '%dp' % PRESET_HEIGHTS[preset]), 'plan_failed', str(e))
    plan = load(patch) if patch else None
    if isinstance(plan, dict):
        exe = executable()
        ok = all(bytes.fromhex(m['off']) in exe for mod in plan.get('mods', []) if mod.get('enabled', True)
                 for m in mod.get('memory', []))
        if ok and exe:
            export('KYTY_RENDER_PRESET_PATCH', patch, force=True)
            if E.get('KYTY_UPSCALE_PRESET') != preset: export('KYTY_UPSCALE_PRESET', preset, force=True)
            if preset == user_preset: export('KYTY_RENDER_PRESET_PLAYER', '1', force=True)
            print('kytyps5-run: render preset %s (%s, %s)' % (preset, 'the player\'s' if preset == user_preset else 'default',
                  E.get('KYTY_UPSCALER') if hlx_run else 'the game\'s TAA'), file=sys.stderr)
            if not has_preset and asked_size:
                fallback('render', asked_size, ('fixed:%d' % PRESET_HEIGHTS[preset], '%dp' % PRESET_HEIGHTS[preset]), 'needs_fixed',
                         x=UPSCALER_LABEL.get(E.get('KYTY_UPSCALER'), "Kyty's upscaler"))
        elif asked_size == OWN_SIZE:  # (what was asked for is what runs)
            print('kytyps5-run: no render preset: %s does not match this executable' % os.path.basename(patch), file=sys.stderr)
        else:
            fallback('render', asked_size or '%dp' % PRESET_HEIGHTS[preset], ('game', OWN_SIZE), 'own_size_only',
                     '%s does not match this executable' % os.path.basename(patch))
# Render and output resolution per game: what this title offers, for the Upscaling page's two rows (choices for the next
# start, written to the menu file) and the Decky plugin. title-defaults "resolution" lists what a check run showed to work:
# {"presets": [...], "output_game": [2160, 1080]}. Without it: the render presets this profile ships patches for (Kyty adds
# its own for a title whose dynamic-resolution table is mapped), the outputs of KYTY_OUTPUTS with HLX, and with the game's own
# upscaler only the 4K the PS5 reports.
res = (defaults.get('resolution') if isinstance(defaults, dict) else None) or {}
presets = [p for p in res.get('presets', []) if p in fixed] or offered
out_game = [str(h) for h in res.get('output_game', []) if str(h) in ('2160', '1080')]
export('KYTY_MENU_RENDER_PRESETS', ','.join(presets), force=True)
# A profile maps the game's table of render sizes with runtime.resolution_controller {"kind": "level_table_override"}
# (beta/title-profiles/README.md): Kyty then sets the size while the game runs, with either upscaler.
# (the profile Kyty gets, also when the env file names it)
rc = ((load(shipped or E.get('KYTY_UPSCALER_PROFILE') or '') or {}).get('runtime') or {}).get('resolution_controller') or {}
mapped = isinstance(rc, dict) and rc.get('kind') == 'level_table_override' and not taa.get('startup_render_presets')
# The preset that applies without a player's line, for the menu's label: what this start runs with. A mapped table: the
# preset exported above (title-defaults' only with Kyty's upscalers, so with the game's own and no line it is the game's
# own dynamic resolution, shown as such: gaps.md G14); HLX / FSR 3.1 with render patches: title-defaults' (quality when
# they name none).
td_preset = defaults.get('upscale_preset', '') if isinstance(defaults, dict) and E.get('KYTY_UPSCALER_PROFILE') else ''
render_default = E.get('KYTY_UPSCALE_PRESET', '') if mapped else (td_preset if td_preset in fixed else 'quality') if hlx_run and presets else ''
export('KYTY_MENU_RENDER_DEFAULT', render_default, force=True)
export('KYTY_MENU_OUTPUT_GAME', ','.join(h for h in out_game if h != '2160'), force=True)
# A shipped profile lists in game.untested_title_ids the IDs it was not checked on (another region's copy, shipped on
# its author's word: gaps.md G18, G29). Kyty's own checks of the executable still run; the menu and Decky mark the
# upscaler and frame generation options "Not checked on this game yet" (picture/control/imageOptions.cpp, the `untested` note).
untested = (((load(shipped) or {}).get('game') or {}).get('untested_title_ids') or []) if shipped else []
export('KYTY_MENU_PROFILE_UNTESTED', '1' if title in untested else '', force=True)
# HLX output below 4K is offered where the render size comes from a mapped table, or from startup
# render patches with the profile's final composite (PPSA38500: HLX's output is the composite's scene; an output at or
# above the preset's render height applies, one below it keeps 4K and logs hlx_output_kept).
# A profile with neither (PPSA03671's) leaves the render size to the game: HLX keeps 4K.
# (written: the size that Kyty writes into the game's mode table counts as such a patch, picture/run/title.cpp Written)
written = E.get('KYTY_UPSCALER_RR_COMPOSITE') == '1' and E.get('KYTY_RENDER_MODE_TABLE') != '0'
hlx_comp = bool((taa.get('startup_render_presets') or written) and (taa.get('upscale_composite') or {}).get('shader_hash'))
hlx_out = bool(E.get('KYTY_UPSCALER_PROFILE') and (hlx_comp or mapped))
# (a title with a PSSR route: the route's packets are upscaled to that size and stretched, picture/upscale/imageLayout.cpp)
# (a profile that names the engine's upsampling TAA shader: the engine's TAA step writes at that size, renderDrsBounds.cpp,
#  unless one of that backend's switches is off: then nothing applies the size)
eng_prof = bool(E.get('KYTY_UPSCALER_PROFILE') and taa.get('upsampling_shader_hashes'))
eng_out = eng_prof and E.get('KYTY_RENDER_DRS_UPSAMPLING') != '0' and E.get('KYTY_RENDER_DRS_BOUNDS') != '0'
out_kyty = KYTY_OUTPUTS if hlx_out or _route is not None or eng_out else ()
export('KYTY_MENU_OUTPUT_HLX', ','.join(out_kyty), force=True)
# The menu's HLX DLSS backend row (next start) needs a helper with the Vulkan route: 1, or "built" when HelixSR's
# Vulkan kernels are built already (hlx_vk_built, above).
try:
    with open(os.path.join(share, 'hlx', 'helper', 'hlx_server.exe.so'), 'rb') as f: hlx_vk = b'HLX_SERVER backend vulkan' in f.read()
except OSError: hlx_vk = False
export('KYTY_MENU_HLX_VULKAN', ('built' if hlx_vk_built else '1') if hlx_vk else '', force=True)
# What a start could still build of HLX DLSS, for the menu's question (src/graphics/presentation/dlssSetup.h): how long it takes, in the words
# of the set-up's own clock, or why it cannot. Nothing: all is built.
def dlss_setup():
    script = next((p for p in (os.path.join(here, 'kytyps5-setup-helix-dlss.sh'), '/usr/lib/kytyps5-native/kytyps5-setup-helix-dlss.sh') if os.access(p, os.X_OK)), None)
    if script is None: return 'missing:dlss_setup'
    # (HelixSR's release 0.6 GB unpacked, its tools 1 GB, once; then the shaders and the DLL)
    there = glob.glob(os.path.join(share, 'helixsr-release/*/helixsr-setup.sh')) and os.path.isdir(os.path.join(os.path.dirname(share), 'HelixSR/dxc-win'))
    try:
        if shutil.disk_usage(share).free < (500 << 20 if there else 2 << 30): return 'missing:dlss_space'
    except OSError: pass
    try:
        words = subprocess.run([sys.executable, os.path.join(os.path.dirname(script), 'kytyps5-setup-progress.py'), '--words', os.path.join(share, 'hlx/dlss-setup-times')],
                               stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, timeout=10).stdout.strip()
    except (OSError, subprocess.SubprocessError): words = ''
    return (words or '|') + ('|auto' if E.get('KYTYPS5_HLX_DLSS_AUTO') != '0' else '')
export('KYTY_MENU_DLSS_SETUP', '' if dlss_built and (hlx_vk_built or not hlx_vk) else dlss_setup(), force=True)
# The player's output resolution with the game's own upscaler: the title is told of a 1080p output
# (KYTY_VIDEO_OUT_RESOLUTION, videoOut.cpp) and sizes its frame for it. Only for a title checked at 1080; the env file's
# KYTY_VIDEO_OUT_RESOLUTION wins. With HLX the emulator reads KYTY_UPSCALE_OUTPUT itself (KYTY_OUTPUTS; 2160 = 4K).
out_h = user_output.lower().removesuffix('p')
if eng_prof and not eng_out and not hlx_out and _route is None and hlx_run and E.get('KYTY_UPSCALE_OUTPUT', '') in KYTY_OUTPUTS:
    fallback('output', E['KYTY_UPSCALE_OUTPUT'] + 'p', ('2160', '4K'), 'flag_off',
             'KYTY_RENDER_DRS_UPSAMPLING or KYTY_RENDER_DRS_BOUNDS is 0')
    export('KYTY_UPSCALE_OUTPUT', '', force=True)
elif out_h == '1080' and '1080' in out_game and not hlx_run:
    if not E.get('KYTY_VIDEO_OUT_RESOLUTION'):
        export('KYTY_VIDEO_OUT_RESOLUTION', '1080', force=True)
        print('kytyps5-run: output 1080p (the player\'s, the game\'s own upscaler)', file=sys.stderr)
elif out_h == '1080' and out_h not in out_kyty:  # (else it is Kyty's upscaler's, or waits for one)
    if '1080' in out_game and 'KYTY_UPSCALE_OUTPUT' in menu_set:
        unused('KYTY_UPSCALE_OUTPUT', '', "it goes with the game's upscaler")
    else:
        fallback('output', '1080p', ('2160', '4K'), 'needs_game' if '1080' in out_game else 'not_this_game')
        export('KYTY_UPSCALE_OUTPUT', '', force=True)
# E1: HDR asked for and not given (the shell part above)
if E.get('HDR_FB'): fallback('hdr', 'HDR', ('sdr', 'SDR'), E['HDR_FB'], E.get('HDR_FB_DETAIL', ''))
export('KYTY_FALLBACKS', ';'.join(FALLBACKS), force=True)  # (also empty: no stale list from the caller's environment)
for notice in NOTICES:  # after the shell's (KYTY_NOTICE_TITLE / _TEXT: a line each)
    for k, v in zip(('KYTY_NOTICE_TITLE', 'KYTY_NOTICE_TEXT'), notice):
        export(k, (E[k] + '\n' if E.get(k) else '') + v, force=True)
# What is still empty is not there for Kyty: some of its readers take a variable that is there but empty for an answer of its own.
out += ['unset ' + k for k in sorted(EMPTY) if not E.get(k) and k.isidentifier() and k.isascii() and not any(o.startswith('export %s=' % k) for o in out)]
print('\n'.join(out))
PY
) && eval "$SETUP"
# The BC-250 RADV's display-buffer DCC import (Mesa patches 0008/0009 in linux-cachyos-bc250): the driver offers the
# PS5's DCC layouts as read-only import modifiers, which Kyty's DCC import (KYTY_PRESENT_DCC_IMPORT, on by default)
# needs. On by default for Kyty's process only, for wider testing (2026-12-17); after the env file, env-default and the
# title defaults, so RADV_BC250_KYTY_DCC_IMPORT=0 in any of them turns it off. Stock RADV ignores the variable.
export RADV_BC250_KYTY_DCC_IMPORT=${RADV_BC250_KYTY_DCC_IMPORT:-1}
}
# Once more from the environment before it, with these added: what was exported for another upscaler goes.
choose_settings_again() { # <NAME=VALUE>...
	local e
	for e in $(compgen -e); do unset "$e" 2>/dev/null; done
	for e in "${SETTINGS_ENV[@]}" "$@"; do export "$e" 2>/dev/null; done
	choose_settings
}
choose_settings
# HLX DLSS, once per PC, before the game: HelixSR's own setup builds its network here from NVIDIA's DLSS DLL (its
# files are never shipped). Unattended, behind a full-screen progress window (kyty_emulator --progress-screen; under
# gamescope in front like the videos), so nobody looks at a black screen. The player can stop it there (Circle, then Cross): the
# screen makes the file <status>.stop, on which the set-up is ended here (its exit 3).
# It is due when it is not built, for everybody (KYTYPS5_HLX_DLSS_AUTO=0 in the env file: only for a player who has chosen it), and once more for
# KYTY_HLX_BACKEND=vulkan. A failure or a stop is shown for a few seconds, the game starts anyway, and the next start tries again; only a
# rebuild for Vulkan that failed by itself waits a day (the file $VULKAN_FAILED, with the reason). KYTY_DLSS_SETUP_ASKED=1 in the menu
# file (Kyty's menu, "Set up HLX DLSS?") is for one try without that wait.
# When it has not come about and this start was to run it, the settings are chosen once more (KYTYPS5_DLSS_SETUP, in the Python above): the
# upscaler of before runs, the choice stays, and Kyty's menu says why it waits.
# The game never starts beside a set-up: one that the Decky plugin runs, or that a killed run of this script has left, is
# waited for on the same screen.

# A line of the status file.
setup_says() { sed -n "s/^$1=//p" "$status" 2>/dev/null | head -1; }
# The menu file without these lines.
menu_without() { # <name>...
	local f=$CONFIG/menu/$TITLE names
	names=$(IFS='|'; echo "$*")
	grep -qsE "^($names)=" "$f" || return 0
	sed -E "/^($names)=/d" "$f" > "$f.new" && mv -f "$f.new" "$f"
}
# The full-screen progress window until the set-up <pid> has ended, and the player's stop.
watch_setup() { # <pid>
	local screen i link=${KYTY_KYTYLINK:-}
	# (KytyLink's switch, as for the game below: who has started it from another device sees there that it goes on, link/setupThere.h)
	[ -n "$link" ] || [ "$(head -1 "$CONFIG/kytylink" 2>/dev/null | tr -d '[:space:]')" != network ] || link=1
	rm -f "$status.stop"
	touch "$VIDEO_FLAG"
	front "$VIDEO_APPID"
	SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1 KYTY_GAMESCOPE_APPID=$VIDEO_APPID KYTY_KYTYLINK=$link KYTY_SETUP_TITLE=$TITLE "$EMU" --progress-screen "$status" >> "$LOG" 2>&1 9>&- &
	screen=$!
	while kill -0 "$1" 2>/dev/null; do
		[ -e "$status.stop" ] && rm -f "$status.stop" && kill "$1" 2>/dev/null
		sleep 0.5
	done
	# The screen closes by itself on done, a few seconds after failed and cancelled; it never outlives this.
	for ((i = 0; i < 30; i++)); do kill -0 $screen 2>/dev/null || break; sleep 0.5; done
	kill $screen 2>/dev/null
	wait $screen 2>/dev/null
	rm -f "$status.stop" "$VIDEO_FLAG"
}
# DLSS_WHY: why this start does not have what it was to run, as a code of FALLBACK_REASONS and, after a |, what follows its text; empty: it has it, or was not to.
helix_dlss_first_start() {
	local hlx=$SHARE/hlx script status pid rc=0 args=() due=1 again='at the next game start' reason
	local dll=$hlx/dlls/hlx-dlss/helixsr.dll json=$hlx/dlls/hlx-dlss/helixsr_setup.json VULKAN_FAILED=$hlx/.vulkan-build-failed
	DLSS_WHY=
	[ -f "$hlx/helper/hlx_server.exe.so" ] || return 0     # HLX is not set up here (no helper, release or Proton)
	for status in "$SHARE/hlx-dlss-setup.status" "$SHARE/.helix-dlss-status"; do
		pid=$(cat "$status.pid" 2>/dev/null)
		if [ -n "$pid" ] && grep -qs kytyps5-setup-helix-dlss "/proc/$pid/cmdline"; then
			echo "== $(date) HLX DLSS: a set-up runs already (pid $pid): the game waits for it" >> "$LOG"
			watch_setup "$pid"
			case $(setup_says state) in done) ;; cancelled) rc=3 ;; *) rc=1 ;; esac
			break
		fi
	done
	local vulkan=0 title='Setting up HLX DLSS (one time)'
	[ "${KYTYPS5_HLX_BACKEND:-${KYTY_HLX_BACKEND:-}}" = vulkan ] && vulkan=1
	if [ -f "$dll" ] && { [ $vulkan = 0 ] || grep -qs '"vulkan": true' "$json"; }; then # all is built
		menu_without KYTY_DLSS_SETUP_ASKED KYTY_UPSCALER_BEFORE
		rm -f "$VULKAN_FAILED"
		return 0
	fi
	if [ $vulkan = 1 ]; then # (HelixSR's Vulkan kernels too, which its helixsr_setup.json names; the first set-up builds them with the rest)
		args=(--vulkan) title='Building HLX DLSS for Vulkan (one time)'
		[ -f "$dll" ] && args=(--rebuild --vulkan)
	fi
	if [ -f "$dll" ] && [ "$DLSS_CHOSEN" != now ] && [ -n "$(find "$VULKAN_FAILED" -mmin -1440 2>/dev/null)" ]; then
		due=0
		reason=$(head -1 "$VULKAN_FAILED")
		DLSS_WHY="set_up_failed|${reason:+: $reason}. Kyty tries again a day after that"
	elif [ "${KYTYPS5_HLX_DLSS_AUTO:-1}" = 0 ] && [ -z "$DLSS_CHOSEN" ]; then
		due=0 DLSS_WHY=set_up_off
	fi
	for script in "$HERE/kytyps5-setup-helix-dlss.sh" /usr/lib/kytyps5-native/kytyps5-setup-helix-dlss.sh; do
		[ -x "$script" ] && break
	done
	[ -x "$script" ] || due=0 DLSS_WHY=no_set_up
	if [ $rc = 0 ] && [ $due = 1 ]; then # (not again right after another one was stopped or failed)
		status=$SHARE/.helix-dlss-status
		printf 'title=%s\nstate=running\npercent=-1\ntext=Starting...\nnote=The game starts by itself when it is done.\n' "$title" > "$status"
		echo "== $(date) HLX DLSS: first-time setup ($hlx/logs/helix-dlss-setup.log), $([ -n "$DLSS_CHOSEN" ] && echo "chosen by the player" || echo "not chosen, for later")" >> "$LOG"
		# In the background, so that a stop is taken at once: the player's, and one of this script, whose traps end it (Ctrl-C does not
		# reach what a script has in the background). Without the lock, which a leftover of it must not hold.
		"$script" --auto --status "$status" "${args[@]}" 9>&- &
		SETUP_JOB=$!
		watch_setup "$SETUP_JOB"
		wait "$SETUP_JOB" || rc=$?
		SETUP_JOB=
		[ $rc = 143 ] && rc=3 # (stopped before it had begun)
	fi
	if [ $rc != 0 ]; then
		reason=$(setup_says reason)
		if [ $rc = 3 ]; then
			DLSS_WHY='set_up_stopped|'
		else
			DLSS_WHY="set_up_failed|${reason:+: $reason}"
			[ "$(setup_says retry)" = day ] && echo "$reason" > "$VULKAN_FAILED" && again='in a day'
		fi
		echo "== $(date) HLX DLSS: ${DLSS_WHY/|/} (exit $rc), tried again $again" >> "$LOG"
		DLSS_WHY="$DLSS_WHY. Kyty tries again $again"
	elif [ $due = 1 ]; then
		echo "== $(date) HLX DLSS setup: ready" >> "$LOG"
		rm -f "$VULKAN_FAILED"
		menu_without KYTY_UPSCALER_BEFORE
	fi
	rm -f "$SHARE/.helix-dlss-status"
	menu_without KYTY_DLSS_SETUP_ASKED
	# (it has all it needs after all, or was not to run it)
	{ [ -f "$dll" ] || [ "${KYTY_UPSCALER:-}" != hlx_dlss_e ]; } && { [ $vulkan = 0 ] || grep -qs '"vulkan": true' "$json"; } && DLSS_WHY=
	return 0
}
helix_dlss_first_start
[ -z "$DLSS_WHY" ] || choose_settings_again "KYTYPS5_DLSS_SETUP=$DLSS_WHY"
unset KYTYPS5_DLSS_SETUP
# Per-launch flip traces: with KYTY_NATIVE_GPU_FLIP_TRACE Kyty writes flips.csv into its working directory and each
# launch starts it anew. Before a launch and after the game exits, a flips.csv there goes to
# logs/flips-<title>-<start>.csv, named from flips.owner (written at each launch; a launch stopped with its unit leaves
# its file for the next launch to move). The newest 40 of these files are kept.
keep_flips() {
	local f=$SHARE/data/flips.csv o=$SHARE/data/flips.owner name
	if [ -s "$f" ]; then
		name=$(cat "$o" 2>/dev/null)
		name=${name:-unknown-$(date -r "$f" +%Y%m%d-%H%M%S)}
		mv -f "$f" "$SHARE/logs/flips-$name.csv"
	fi
	rm -f "$o"
	ls -1t "$SHARE"/logs/flips-*-20[0-9][0-9][0-1][0-9][0-3][0-9]-[0-2][0-9][0-5][0-9][0-5][0-9].csv 2>/dev/null |
		tail -n +41 | while read -r old; do rm -f "$old"; done
}
keep_flips
printf '%s-%s\n' "$TITLE" "$(date +%Y%m%d-%H%M%S)" > "$SHARE/data/flips.owner"
MARKER=$SHARE/data/.exit-$TITLE
# Why the game ended: Kyty writes it when it ends the game itself (its native GPU mode could not start or go on), else
# end_reason for a crash; end_notice shows it.
END_NOTICE=$SHARE/data/.end-notice-$TITLE
rm -f "$MARKER" "$VIDEO_FLAG" "$END_NOTICE"
# A game that crashed or ended by an error (G377): the reason from its exit status, in the same file. Nothing for Exit game
# (0), Restart game, a stop from outside (HUP, INT, TERM), a player who had already left from the Home menu, and exit 70
# without a reason of Kyty's: that is a GPU that did not come free, and the screen needs the GPU.
status_words() { # <exit status>
	case $1 in 129 | 130 | 137 | 143) echo "Ended from outside (status $1)"; return ;; esac
	if [ "$1" -gt 128 ] && [ "$1" -lt 193 ]; then echo "It crashed (SIG$(kill -l $(($1 - 128)) 2>/dev/null))"; else echo "It ended with the error status $1"; fi
}
end_reason() { # <exit status> <1: the player left from the menu>
	local title='Your game ran into a problem and had to close.' face=crash text where refused
	local note="Anything you hadn't saved is lost." again='Start again'
	KYTYS_REASON=0
	# By KytyLink's service: whoever wanted it knows. (The word may come at any moment. A restart leaves it alone: the next start sees it before there is an emulator.)
	if [ "$1" != "$RESTART_STATUS" ] && is_unwanted; then
		rm -f "$RUNTIME/kytyps5-stopped" "$END_NOTICE"
		return 0
	fi
	[ -s "$END_NOTICE" ] && { KYTYS_REASON=1; return 0; }
	# (an end without a problem: the next crash is no "same as last time")
	[ "$2" = 1 ] && { rm -f "$LAST_END"; return 0; }
	[ "$1" = 0 ] && rm -f "$LAST_END"
	case $1 in 0 | "$RESTART_STATUS" | 70 | 129 | 130 | 143) return 0 ;; esac
	END_DETAILS=$(end_details "$1")
	where=$(sed -n 's/^where=//p' <<< "$END_DETAILS")
	refused=$(sed -n 's/^refused=//p' <<< "$END_DETAILS")
	[ -e "$GAME" ] || refused="Not started (status $1)"
	case $1${refused:+r} in
	1r | 65r | 126* | 127*) # Kyty refused the game's path or an option, or could not be run: no game has started
		if [ -e "$GAME" ]; then
			title='The game did not start.' note='Check its settings in the Decky plugin.' again='Try again'
			[[ $refused = *eboot.bin* ]] && note='Its files look incomplete. Copy the game again.'
		else
			title="Kyty can't find this game." face=missing note='Is its drive connected?' again='Try again'
		fi
		text=${refused:-Not started (status $1)} ;;
	137*) text=$(status_words "$1")
		if [ "$(oom_kills)" -gt "$OOM_KILLS" ]; then
			title='Memory ran out, so your game was closed.' face=memory
			note='Lower the render resolution in the Decky plugin.'
		else
			title='Something outside the game closed it.'
		fi ;;
	65*) text=${where:-Kyty found an error it cannot go on from} ;; # (its assert's _Exit(321))
	*) text=$(status_words "$1") ;;
	esac
	# The same end as the last one of this game: starting it again is not the whole advice any more.
	# Only for a place that is known, with the same Kyty and the same version of the game.
	where=${where:+$where, $(stat -c %Y.%s "$EMU" 2>/dev/null), $(sed -n 's/^game_version=//p' <<< "$END_DETAILS")}
	[ -n "$where" ] && [ "$(cat "$LAST_END" 2>/dev/null)" = "$where" ] && note='Same as last time. Please send the report.'
	printf '%s\n' "$where" > "$LAST_END"
	printf 'title=%s\nstate=ended\ntext=%s\nnote=%s\nagain=%s\nface=%s\n' "$title" "$text" "$note" "$again" "$face" > "$END_NOTICE"
}
# The same for KytyLink's service. Nothing for Restart game: the game goes on. "quit" is only for a player who left from the menu, for an app says nothing about it then; when it did not end well after
# that, the words are for the service's log. The status 0 alone does not tell who ended it (Kyty itself says so to the service when it was the game).
say_ended() { # <exit status> <1: the player left from the menu>
	local why=crashed text
	text=$(sed -n 's/^text=//p' "$END_NOTICE" 2>/dev/null | head -1)
	case $1 in "$RESTART_STATUS") return 0 ;; 0) why=unknown ;; 129 | 130 | 137 | 143) why=stopped ;; esac
	if [ "$2" = 1 ]; then
		[ "$1" = 0 ] || text=${text:-$(status_words "$1")}
		why=quit
	fi
	grep -qx 'face=memory' "$END_NOTICE" 2>/dev/null && why=memory
	grep -qx 'face=missing\|title=The game did not start\.' "$END_NOTICE" 2>/dev/null && why=not-started
	ended_by "$1" "$why" "$text"
}
LAST_END=$SHARE/data/.last-end-$TITLE
# How often the kernel's out-of-memory killer took a process of this unit.
oom_kills() {
	local n
	n=$(sed -n 's/^oom_kill //p' "/sys/fs/cgroup$(sed -n 's/^0:://p' /proc/self/cgroup 2>/dev/null)/memory.events" 2>/dev/null)
	echo "${n:-0}"
}
OOM_KILLS=$(oom_kills)
RUN_FROM=$EPOCHSECONDS LOG_FROM=$(stat -c %s "$LOG" 2>/dev/null || echo 0) END_DETAILS=
# What the screen and its QR code say beside the reason: the game's name and version, what the log says about the crash
# (where=, for end_reason), the report's lines, and the switches this start was given by the player's own files and options, the
# most special first (the title defaults are known from the build). No user name and no path of the home folder. The report is
# written to the log as well, with all switches.
end_details() { # <exit status>
	PARAM=$PARAM python3 -I - "$1" "$TITLE" "$LOG" "$LOG_FROM" "$((EPOCHSECONDS - RUN_FROM))" "$CONFIG" \
		"$([ "$KYTYS_REASON" = 1 ] && sed -n 's/^text=//p' "$END_NOTICE")" "${GAME_OPTIONS[@]}" <<'PY' 2>/dev/null
import glob, json, os, re, signal, sys, time
status, title, log, start, ran, config, reason = sys.argv[1:8]
status, start, ran = int(status), int(start), int(ran)
home, user = os.path.expanduser('~'), os.environ.get('USER') or os.path.basename(os.path.expanduser('~'))
def clean(s, most=200): # (people publish the report: of a path only the last part stays, drives and folders carry names)
    s = ''.join(c if c.isprintable() else ' ' for c in s)
    s = re.sub(r'(?<![\w.])(?:~|' + re.escape(home) + r')?/(?=\S)(?:[^/]*/)+', '.../', s.replace(home + '/', '~/')).replace(home, '~')
    if user: s = re.sub(r'(?i)(?<![a-z0-9])' + re.escape(user) + r'(?![a-z0-9])', '<user>', s)
    return s.strip()[:most]
def say(key, value):
    if value: print(key + '=' + value)
def signame(n):
    try: return signal.Signals(n).name
    except ValueError: return 'signal %d' % n
name = version = ''
try:
    p = json.loads(os.environ.get('PARAM', ''))
    version = clean(str(p.get('contentVersion') or ''), 12)
    t = p.get('localizedParameters') or {}
    name = clean(str((t.get(t.get('defaultLanguage')) or {}).get('titleName') or ''), 80)
except (ValueError, AttributeError, TypeError): pass
say('game', name); say('game_id', clean(title, 40)); say('game_version', version)
# The last error block of this run, and the frames of the title's own code before it.
text = ''
try:
    with open(log, 'rb') as f:
        f.seek(max(start, os.path.getsize(log) - 4000000))
        text = f.read().decode('utf-8', 'replace')
except OSError: pass
where = error = ''
frames = []
if status == 65:
    # (Kyty's assert ends its text with a line break or not: " in <file>:<line>" follows on a line of its own or on the same)
    m = list(re.finditer(r'^--- (?:Fatal )?Error ---\n(.{0,2000}?)\n? in (?:[^\s]*/)?([^/\s]+\.(?:cpp|inc|h):\d+)$', text, re.M | re.S))
    if m:
        error, place = clean(m[-1].group(1)), clean(m[-1].group(2), 60)
        before = text[max(0, m[-1].start() - 16000):m[-1].start()]
        # (number 0 is the place of the crash itself, which the error names)
        frames = re.findall(r'^  \[ *[1-9]\d*\] [0-9a-f]+ ([\w.+-]+\+0x[0-9a-f]+)( \(a guess\))?', before[max(0, before.rfind('\ncall stack (')):], re.M)[:6]
        h = re.search(r'Unhandled host exception: type=\d+ code=(\d+) pc=0x0*([0-9a-f]+)(?: \((eboot\+0x[0-9a-f]+)\))?', error)
        if h and re.search(r'^guest fatal assert', text[max(0, m[-1].start() - 12000):m[-1].start()], re.M):
            where = 'The game stopped itself at ' + (h.group(3) or '0x' + h.group(2))
        elif h: where = ('It crashed at %s (%s)' % (h.group(3), signame(int(h.group(1))))) if h.group(3) else 'It crashed outside its own code (%s)' % signame(int(h.group(1)))
        elif error.startswith('Guest abort'): # (the title's own abort(): Kyty names the caller before)
            a = re.findall(r'^Guest abort: called from 0x[0-9a-f]+ \((\S+?)(?:\.bin)?\+(0x[0-9a-f]+)\)', text, re.M)
            where = 'The game stopped itself' + (' at %s+%s' % a[-1] if a else '')
        elif re.match(r"Can't open \S*/eboot\.bin$", error): say('refused', error) # (no game has started)
        else: where = 'Kyty stopped: ' + error
        error += ' in ' + place
# Refused before a game began: Kyty prints why, then how it is used.
if status == 1:
    m = list(re.finditer(r'^(.+)\n(?:Debug|Release), .*, ver = .*\n', text, re.M))
    if m: say('refused', clean(m[-1].group(1), 160) or 'Kyty refused an option')
    elif not text.strip() or os.environ.get('KYTYPS5_LOG') == '0':
        if ran < 10: say('refused', 'Not started (status 1)')
say('where', where)
report = [', '.join(x for x in (name, title, version) if x)]
how = signame(status - 128) + ', ' if 128 < status < 193 else ''
report.append('Ended: %sstatus %d after %s' % (how, status, '%d h %02d min' % (ran // 3600, ran // 60 % 60) if ran >= 3600 else '%d min %02d s' % (ran // 60, ran % 60)))
if reason: report.append('Reason: ' + clean(reason, 160))
if status == 1 and m: report.append('Refused: ' + clean(m[-1].group(1), 160))
if where and not where.startswith('Kyty stopped'): report.append(where)
elif error: report.append('Error: ' + clean(error, 160))
if frames: report.append('Called from: ' + ' '.join((x[6:] if x.startswith('eboot+') else x) + ('?' if guess else '') for x, guess in frames))
ids = ''
for f in glob.glob('/sys/class/drm/card*/device/device'):
    try: ids += open(f).read()
    except OSError: pass
report.append(('BC-250' if '0x13fe' in ids else 'PS5' if '0x13da' in ids or '0x13fc' in ids else 'Other GPU') + ', kernel ' + os.uname().release)
report.append(time.strftime('%Y-%m-%d %H:%M'))
flags, seen = [], set()
def flag(key, value):
    if key in seen or key == 'KYTYPS5_PIN' or not re.match(r'(KYTY|RADV|AMD|VK|HLX|MESA)', key) or re.search(r'USER_?NAME|TOKEN|PASS|SECRET', key): return
    seen.add(key)
    flags.append(re.sub(r'^KYTY_', '', key) + '=' + clean(value, 80))
for a in sys.argv[8:]:
    if a.startswith('--') and not a.startswith('--user-name'): flags.append('='.join(clean(x, 80) for x in a.split('=', 1)))
for path in ('menu/' + title, 'env/' + title, 'env-default'):
    try: lines = open(os.path.join(config, path), encoding='utf-8', errors='replace').read().splitlines()
    except OSError: continue
    for l in lines:
        k, eq, v = l.split('#')[0].strip().partition('=')
        if eq: flag(k, os.environ.get(k, v)) # (what this start really had)
for l in report: say('report', l)
for l in flags: say('flag', l)
try:
    with open(log, 'a', encoding='utf-8') as f:
        f.write('== report\n' + ''.join('   ' + l + '\n' for l in report) + '   Flags (without KYTY_): ' + ' '.join(flags) + '\n')
except OSError: pass
PY
}
end_notice() { # <exit status>
	[ -s "$END_NOTICE" ] || return 0
	[ -n "$END_DETAILS" ] || END_DETAILS=$(end_details "$1")
	local log="Log: $LOG"
	[ "${LOG#"$HOME"/}" = "$LOG" ] || log="Log: ~/${LOG#"$HOME"/}"
	[ "${KYTYPS5_LOG:-1}" = 0 ] && log='Logging is off for this game (KYTYPS5_LOG=0)'
	{
		[ "$KYTYS_REASON" = 1 ] && case $1 in 70 | 71 | 72) echo face=gpu ;; *) echo face=crash ;; esac
		[ "$KYTYS_REASON" = 1 ] && echo "again=$([ "$1" = 72 ] && echo Try || echo Start) again"
		grep -v '^where=\|^refused=' <<< "$END_DETAILS"
		grep -q '^game_id=' <<< "$END_DETAILS" || echo "game_id=$TITLE"
		echo "log=$log"
	} >> "$END_NOTICE"
	echo "== $(date) $([ "$KYTYS_REASON" = 1 ] && echo 'ended by Kyty' || echo 'ended unexpectedly'): $(sed -n 's/^text=//p' "$END_NOTICE")" >> "$LOG"
	# KYTYPS5_END_SCREEN=0: the reason goes to the log only, for test runs, where nobody is there to put the screen away and each crash would
	# cost its minute. A test series (KYTYPS5_SERIES_STEAM_DOWN) has it off unless this says 1.
	local shown=${KYTYPS5_END_SCREEN:-}
	[ -n "$shown" ] || { [ -n "${KYTYPS5_SERIES_STEAM_DOWN:-}" ] && shown=0 || shown=1; }
	[ "$shown" = 0 ] && echo "== $(date) end screen not shown (test run)" >> "$LOG"
	if [ "$LAUNCHER" = 0 ] && [ "$shown" != 0 ]; then
		touch "$VIDEO_FLAG"
		front "$VIDEO_APPID"
		# In the background with a wait, so a stop of this script is not held up by the screen (it closes when we end). It
		# stays 60 seconds, for a photo of its QR code. Circle: on to Steam. Cross (its status 10): the game starts again, as
		# with Restart game (below).
		SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1 KYTY_GAMESCOPE_APPID=$VIDEO_APPID "$EMU" --progress-screen "$END_NOTICE" >> "$LOG" 2>&1 &
		local screen=$!
		# Not longer than 70: on a GPU that hangs the window never opens, and the process may not even take a kill. Steam comes
		# back without it then.
		local i=0
		while kill -0 $screen 2>/dev/null && [ $i -lt 140 ]; do
			next_says 10 && [ "$next_word" = waits ] && kill -KILL $screen 2>/dev/null # (a start from another device waits for this one to be put away, and says so each second)
			sleep 0.5
			i=$((i + 1))
		done
		if [ $i -lt 140 ]; then
			wait $screen 2>/dev/null
			[ $? = 10 ] && EMU_STATUS=$RESTART_STATUS AGAIN=1
		else
			kill -KILL $screen 2>/dev/null
			echo "== $(date) the end screen did not close (a hung GPU?): going on without it" >> "$LOG"
		fi
		rm -f "$VIDEO_FLAG"
	fi
	rm -f "$END_NOTICE"
}
front "$GAME_APPID"
[ -n "${KYTYPS5_RESTARTS:-}" ] || hdr_back # (of a run whose script was ended before it could)
# (gamescopectl does not say that a gamescope is too old to have the setting: 3.17 has it)
if [ "$hdr_display" = 1 ] && command -v gamescopectl > /dev/null && grep -qaF hdr_content_driven "$(command -v gamescope)" 2>/dev/null; then
	export KYTY_SDR_OUTPUT_FILE=$SDR_SHOWN
else
	unset KYTY_SDR_OUTPUT_FILE
fi
# KYTYPS5_OOM_ADJ=<n> (the env file, or env-default for every game; unset: off): Kyty and everything it starts get
# oom_score_adj <n> (-999 to 1000) instead of the session's 200, so that when RAM runs out the kernel's OOM killer picks
# another process first (a lower value is picked later; system services have 0). Called in the block below that runs
# Kyty: $BASHPID is that subshell, and the processes it starts inherit the value; this script, the videos and Steam's
# helpers keep theirs. HLX's helper still sets 1000 for itself (nativeUpscaler.cpp), so it stays first in line. A value
# below the current one needs root: choom then runs through sudo -n (never asks for a password; refused, the log says so
# and the game starts as before). -1000 (never killed) is refused: the kernel would kill everything else first.
# gamescope and its Xwayland servers (this user's) get the same value when it is lower than theirs (never raised): the
# game ends with them, and at the session's 200 they were next in line after HLX's helper. At the same value the kernel
# picks the process with more memory first (Kyty, several GB, before gamescope's ~50 MB), so a game that has to go goes
# before the display it runs on. They keep the value after the game: they are the session (Steam's UI runs on them), and
# the next start sets the same; a restarted gamescope session starts at 200 again.
oom_adj_display() { # <value>
	local p cur now
	for p in $(pgrep -u "$(id -u)" -x 'gamescope|gamescope-wl|Xwayland'); do
		cur=$(cat "/proc/$p/oom_score_adj" 2>/dev/null) || continue
		if [ "$cur" -le "$1" ]; then
			echo "oom_score_adj: $(cat "/proc/$p/comm" 2>/dev/null) $p left at $cur (not above $1)"
			continue
		fi
		"$choom" -n "$1" -p "$p" >/dev/null 2>&1 || sudo -n "$choom" -n "$1" -p "$p" >/dev/null 2>&1
		now=$(cat "/proc/$p/oom_score_adj" 2>/dev/null)
		echo "oom_score_adj: $(cat "/proc/$p/comm" 2>/dev/null) $p $([ "$now" = "$1" ] && echo "$now (was $cur)" || echo "not set, left at $now")"
	done
}
oom_adj() {
	local want=${KYTYPS5_OOM_ADJ:-} cur now choom
	[ -n "$want" ] || return 0
	cur=$(cat "/proc/$BASHPID/oom_score_adj" 2>/dev/null)
	case ${want#-} in '' | *[!0-9]*) want=x ;; *) [ ${#want} -gt 5 ] && want=x ;; esac
	[ "$want" = x ] || want=$(( ${want%%[0-9]*}10#${want#-} ))   # (10#: 0500 is 500, not octal)
	if [ "$want" = x ] || [ "$want" -lt -999 ] || [ "$want" -gt 1000 ]; then
		echo "oom_score_adj: KYTYPS5_OOM_ADJ='$KYTYPS5_OOM_ADJ' is not -999 to 1000: left at $cur"
		return 0
	fi
	choom=$(command -v choom || echo /usr/bin/choom)
	"$choom" -n "$want" -p "$BASHPID" >/dev/null 2>&1 || sudo -n "$choom" -n "$want" -p "$BASHPID" >/dev/null 2>&1
	now=$(cat "/proc/$BASHPID/oom_score_adj" 2>/dev/null)
	if [ "$now" = "$want" ]; then
		echo "oom_score_adj $now for Kyty and what it starts (KYTYPS5_OOM_ADJ; was $cur)"
	else
		echo "oom_score_adj: $want not set (KYTYPS5_OOM_ADJ; below $cur it needs sudo -n $choom): left at $now"
	fi
	oom_adj_display "$want"
}
{
	echo "== $(date) $GAME"
	if [ -S /run/kyty-lodhw.sock ] && [ ! -w /run/kyty-lodhw.sock ]; then
		echo "Cannot access /run/kyty-lodhw.sock. Check membership in the render group and log out and back in."
	fi
	oom_adj
	[ ${#ADDCONT_ARGS[@]} -gt 0 ] && echo "add-ons: ${ADDCONT_ARGS[*]}"
	[ ${#PATCH_ARGS[@]} -eq 0 ] || echo "patches from ${PATCH_ARGS[*]}" | sed 's/ --game-patch//g'
	[ -z "$PATCH_ONE" ] || echo "this emulator takes one patch file: the others are left out"
	[ -z "$PATCH_OTHER" ] || echo "patches in $PATCH_OTHER are for version '$patch_version', the game is '$game_version': left out"
	if [ ${#VBLANK_ARGS[@]} -gt 0 ]; then
		echo "refresh rate from $VBLANK_FILE: $vblank_hz Hz"
	elif [ -n "$VBLANK_FILE" ]; then
		echo "refresh rate in $VBLANK_FILE is '$vblank_hz', not 30 to 360: left out"
	fi
	if [ -n "${KYTY_AUDIO_CHANNELS:-}" ]; then
		echo "audio channels from $AUDIO_FILE: $KYTY_AUDIO_CHANNELS"
	elif [ -n "$AUDIO_FILE" ] && [ "$audio_channels" != auto ]; then
		echo "audio channels in $AUDIO_FILE are '$audio_channels', not 2, 6, 8 or auto: left out"
	fi
	if [ ${#PRESENT_ARGS[@]} -gt 0 ]; then
		echo "present mode from $PRESENT: $present_mode"
	elif [ -f "$PRESENT" ]; then
		echo "present mode in $PRESENT is '$present_mode', not Fifo, Mailbox or Immediate: left out"
	fi
	# KYTYPS5_LOG=0 (the env file): Kyty's own output is dropped and its diagnostics that cost time are off (the GEM
	# lock statistics, the page-table journal); this log keeps the start and exit lines.
	# KYTY_PRESENT_QUEUE_HIGH=1: kyty-gpu-right (install-helper.sh --gpu-priority, or the Decky plugin) starts Kyty with the right to a GPU queue of high priority, which Kyty uses once at its start and gives up.
	RIGHT=()
	if [ "${KYTY_PRESENT_QUEUE:-1}" != 0 ] && [ "${KYTY_PRESENT_QUEUE_HIGH:-0}" != 0 ] && [ "${EMU:0:1}" = / ] &&
		grep -qaF KYTY_GPU_RIGHT "$EMU"; then # (an emulator from before it would keep the right, and the title's code with it)
		for a in /usr/local/bin /var/usrlocal/bin /var/lib/kyty-lodhw; do
			# (Tried first: a starter that does not work must not keep the game from starting.)
			[ -x "$a/kyty-gpu-right" ] && "$a/kyty-gpu-right" /bin/sh -c : 2>/dev/null && RIGHT=("$a/kyty-gpu-right") && break
		done
	fi
	unset KYTY_GPU_RIGHT
	[ ${#RIGHT[@]} -eq 0 ] || export KYTY_GPU_RIGHT=${RIGHT[0]} # (for the title's next program: loadExec.cpp)
	run_emu() {
		if [ "$LAUNCHER" = 1 ]; then
			# The title's patch files (with one that the launcher names, its cheats, only the file that comes with Kyty),
			# the launcher's arguments and the title defaults' flags.
			local patch=("${PATCH_ARGS[@]}") a
			for a in "${LAUNCHER_ARGS[@]}"; do [ "$a" = --game-patch ] && { patch=("${KYTYS_PATCH[@]}") && takes_several || patch=(); }; done
			SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1 KYTY_EXIT_MARKER="$MARKER" KYTY_RESTART_EXIT_CODE=$RESTART_STATUS \
				KYTY_END_NOTICE="$END_NOTICE" "${RIGHT[@]}" "$EMU" \
				"${patch[@]}" "${LAUNCHER_ARGS[@]}" "${EXTRA_ARGS[@]}"
			return
		fi
		SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1 KYTY_EXIT_MARKER="$MARKER" KYTY_RESTART_EXIT_CODE=$RESTART_STATUS \
			KYTY_END_NOTICE="$END_NOTICE" KYTY_GAMESCOPE_APPID=$GAME_APPID "${RIGHT[@]}" "$EMU" --game "$GAME" \
			--screen-width "${SCREEN%x*}" --screen-height "${SCREEN#*x}" --fullscreen --no-splash --skip-notice-screen $HDR_ARGS $LANGUAGE_ARGS \
			"${ADDCONT_ARGS[@]}" "${PATCH_ARGS[@]}" "${PRESENT_ARGS[@]}" "${VBLANK_ARGS[@]}" "${USER_ARGS[@]}" "${EXTRA_ARGS[@]}"
	}
	# The mouse cursor hides after 2 s without mouse activity and a mouse brings it back; the controller's touch pad
	# moves no cursor, since kyty-lodhw holds it while the game runs. KYTYPS5_HIDE_CURSOR=0 (the env file) keeps it shown.
	[ "$LAUNCHER" = 1 ] || [ "${KYTYPS5_HIDE_CURSOR:-1}" = 0 ] || EXTRA_ARGS+=(--hide-cursor)
	# KYTYPS5_TRINITY=1 (the game's env file; env-default does not set it): PS5 Pro mode (--trinity) for a title whose
	# param.sfo allows it (Kyty logs "title Trinity support=yes/no"). Pro mode costs memory and GPU time (Kyty adds 1216 MiB
	# to the title's memory); its PSSR passes are written on the native GPU path only with KYTY_NATIVE_PSSR. Unset: off.
	if [ "${KYTYPS5_TRINITY:-0}" = 1 ]; then
		EXTRA_ARGS+=(--trinity)
		echo "PS5 Pro mode requested (KYTYPS5_TRINITY=1)"
	fi
	# KytyLink, the system's switch: every game can be shown on another device. Its service has the door when there is one, else the
	# game itself listens (docs/KYTYLINK.md).
	link_word=
	[ ! -f "$CONFIG/kytylink" ] || link_word=$(head -1 "$CONFIG/kytylink" | tr -d '[:space:]')
	case $link_word in
	network) export KYTY_KYTYLINK=${KYTY_KYTYLINK:-1} ;;
	on) [ -n "${KYTY_KYTYLINK:-}" ] || echo "KytyLink is off: 'on' in $CONFIG/kytylink is from before it was open to the home network. Switch it on in the Decky plugin" ;;
	esac
	# The game's VR headset setting: with automatic, or without a setting for a game that supports VR (Kyty looks, --vr-auto),
	# it is played in a headset when one is there, wherever that comes from: a device of KytyLink's, the headset app before it
	# (KYTY_VR_LINK in the env file), or this PC (KYTY_OPENXR=1). When none can come it runs as with off.
	vr_word=
	if [ -f "$CONFIG/vr/$TITLE" ]; then
		vr_word=$(head -1 "$CONFIG/vr/$TITLE" | tr -d '[:space:]')
		case $vr_word in
		automatic | on) vr_word=automatic ;;
		off) ;;
		*)
			echo "VR headset in $CONFIG/vr/$TITLE is '$vr_word', not automatic or off: left out"
			vr_word=
			;;
		esac
	fi
	case $PLAY_ON in
	screen) vr_word=off ;;
	headset) vr_word=automatic ;;
	esac
	[ -z "$PLAY_ON" ] || echo "started from another device: on the $PLAY_ON, for this one time"
	[ -z "$vr_word" ] || export KYTY_VR_SETTING=$vr_word # (for the menu: what this start was given)
	for a in "${LAUNCHER_ARGS[@]}"; do [ "$a" = --vr ] && export KYTY_VR_LAUNCHER=1; done # (the same: Off does not last)
	case $vr_word in
	off) ;;
	automatic)
		EXTRA_ARGS+=(--vr)
		# (--vr by hand looks for a headset on this PC, which starts SteamVR. This one was not given by hand.)
		[ -n "${KYTY_VR_LAUNCHER:-}" ] || export KYTY_OPENXR=${KYTY_OPENXR:-0}
		echo "VR headset automatic (from $CONFIG/vr/$TITLE)"
		;;
	*) EXTRA_ARGS+=(--vr-auto) ;;
	esac
	# KytyLink's service ends the game as this shell's child: it has to know the shell before there is one. And whether the
	# game will come to it at all.
	RUN_SHELL=$BASHPID
	RUN_LINK=0
	[ "${KYTY_KYTYLINK:-}" != 1 ] || RUN_LINK=1
	running_is runs
	is_unwanted && exit 143
	if [ "${KYTYPS5_LOG:-1}" = 0 ]; then
		EXTRA_ARGS+=(--printf-direction Silent)
		export KYTY_GEM_LOCK_STATS=${KYTY_GEM_LOCK_STATS:-0} KYTY_NATIVE_GPU_VA_JOURNAL=${KYTY_NATIVE_GPU_VA_JOURNAL:-0}
		echo "logging off (KYTYPS5_LOG=0)"
		unset KYTY_CRASH_MEMORY_FILE
		# KYTYPS5_STDERR=<file> (env file): keep raw stdout and stderr (native watch, stats, unresolved imports) while Kyty's printf stays silent.
		if [ -n "${KYTYPS5_STDERR:-}" ]; then run_emu >>"$KYTYPS5_STDERR" 2>&1; else run_emu >/dev/null 2>&1; fi
	else
		run_emu
	fi
	rc=$?
	echo "== exit=$rc"
	exit $rc # this block runs in a subshell: its status is Kyty's (wait below)
} >> "$LOG" 2>&1 &
EMUPID=$!
RUN_SHELL=$EMUPID # (which has said so itself, above)
# Beside the game, until it is gone: the exit video starts as soon as the user leaves from the menu, while the game shuts down.
# And without Steam nothing else sets the base layer: every 2 s the game is put in front, unless the user left or a video plays.
( n=0
while :; do
	[ -e "$MARKER" ] && { play_video "$CONFIG/exit.webm"; rm -f "$MARKER"; exit 10; }
	kill -0 $EMUPID 2>/dev/null || break
	[ ! -e "$SDR_SHOWN" ] || sdr_shown
	n=$(((n + 1) % 20))
	[ $n = 0 ] && [ ! -e "$VIDEO_FLAG" ] && front "$GAME_APPID"
	sleep 0.1
done ) &
WATCH=$!
wait $EMUPID # (its end is seen at once)
EMU_STATUS=$?
vrr_back
has_left && LEFT=1
[ "$EMU_STATUS" = "$RESTART_STATUS" ] && is_unwanted && EMU_STATUS=143 # (both in one moment: it does not go on)
[ "$EMU_STATUS" != 65 ] || [ ! -f "$HERE/kytyps5-crash-names.py" ] || python3 -I "$HERE/kytyps5-crash-names.py" "$LOG" "$LOG_FROM" "$EMU" >> "$LOG" 2>/dev/null
end_reason "$EMU_STATUS" "$LEFT"
say_ended "$EMU_STATUS" "$LEFT"
running_is ended
# Only now: of a title that has not said itself how it ends KytyLink's service asks for five seconds, and takes it for crashed then. The exit video may be longer.
wait $WATCH
end_notice "$EMU_STATUS"
keep_flips
# Restart game from the Home menu (see the top), or Cross on the screen above: once more as started, unless 3 restarts happened in the last 60 s.
# KYTYPS5_RESTARTS holds their times (epoch seconds, the last 60 s only). Any other status (Exit game's 0, a crash, a
# stop) ends the session as before.
if [ "$EMU_STATUS" = "$RESTART_STATUS" ]; then
	now=$(date +%s)
	recent=()
	for t in ${KYTYPS5_RESTARTS:-}; do
		case $t in *[!0-9]* | '') continue ;; esac
		[ $((now - t)) -lt 60 ] && recent+=("$t")
	done
	# (Cross on the end screen is a person's press each time: neither refused nor counted)
	if [ "${AGAIN:-0}" = 0 ] && [ ${#recent[@]} -ge 3 ]; then
		echo "== $(date) restart not done: ${#recent[@]} restarts in the last 60 s already (a loop guard); the game stays closed" >> "$LOG"
	else
		[ "${AGAIN:-0}" = 1 ] || recent+=("$now")
		echo "== $(date) restart from the Home menu or the end screen (status $RESTART_STATUS): starting the game again (${#recent[@]} in the last 60 s)" >> "$LOG"
		env=()
		for e in "${START_ENV[@]}"; do
			case $e in KYTYPS5_RESTARTS=* | KYTYPS5_PLAY_ON=* | KYTY_KYTYLINK_GOES_ON=*) ;; *) env+=("$e") ;; esac
		done
		[ -z "$PLAY_ON" ] || env+=("KYTYPS5_PLAY_ON=$PLAY_ON")
		[ "${AGAIN:-0}" = 1 ] || env+=(KYTY_KYTYLINK_GOES_ON=1) # (KytyLink: whoever sees the game from another device may wait for it)
		# $0 as it was started (a relative path is relative to the directory it was started in). A failed exec falls
		# through to the end of the script, so the EXIT trap still brings Steam back.
		cd "$START_DIR" 2>/dev/null || cd /
		if [ -x "$0" ]; then
			shopt -s execfail
			exec env -i "${env[@]}" KYTYPS5_RESTARTS="${recent[*]:-0}" "$0" "$@" # (never empty: it also marks a restart; 0 is long past)
		fi
		echo "== $(date) restart failed: $0 could not be started again" >> "$LOG"
	fi
	ended_by "$RESTART_STATUS" not-started 'Not restarted' # (the player wanted it to go on)
fi
hdr_back # (not before a restart, which would only change the screen's mode twice)
# The Home menu's "After the game" for the Decky plugin (Settings > System) with Steam kept running (--keep-steam,
# --launcher): done here, the game has ended. With Steam unloaded the EXIT trap does it (restore_steam).
if [ -z "${KYTYPS5_DETACHED:-}" ] && [ -e "$SHARE/decky-install-request" ]; then
	timeout 240 python3 "$HERE/kytyps5-decky.py" install --pending >> "$LOG" 2>&1 || true
fi

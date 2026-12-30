#!/bin/bash
# HLX DLSS, once per PC: HelixSR's own setup builds its DLSS Model E network here from NVIDIA's DLSS DLL. The built
# files contain NVIDIA's work, so they are made on each PC and never shipped.
#
# kytyps5-run.sh runs it before a game whenever the DLL is missing, with --auto --status FILE: unattended (HelixSR's
# --yes, which downloads NVIDIA's DLL from NVIDIA's GitHub under NVIDIA's license), its progress and the time left
# (kytyps5-setup-progress.py) in FILE for kyty_emulator --progress-screen, its output in hlx/logs/helix-dlss-setup.log.
# A failure ends it with exit 1, and FILE has why (reason=, a few words for the player) and when a try makes sense again
# (retry=start or day). SIGTERM to the process in FILE.pid stops it (the screen's Cancel, the Decky plugin's): everything
# it started ends, what is half made goes, FILE says state=cancelled, exit 3. HelixSR's tools that are complete (Python,
# the shader compilers) stay; NVIDIA's DLL and the shaders start again, HelixSR keeps no part of them.
# One at a time, by hand or not (hlx/.dlss-setup.lock): another one ends with exit 4 and touches nothing.
# By hand, with HelixSR's questions: `kytyps5-native --setup-helix-dlss` (package) or the AppImage's
# --setup-helix-dlss; other arguments go to helixsr-setup.sh. The result goes where kytyps5-run.sh's HLX home
# expects it: ${XDG_DATA_HOME:-~/.local/share}/KytyPS5-Native/hlx/dlls/hlx-dlss/helixsr.dll (+ helixsr.ini, and
# HelixSR's helixsr_setup.json: what was built, read by kytyps5-run.sh). With --vulkan (and --rebuild when built
# already) HelixSR also builds its Vulkan kernels, for KYTY_HLX_BACKEND=vulkan; kytyps5-run.sh asks for that by itself.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
SHARE=${XDG_DATA_HOME:-$HOME/.local/share}/KytyPS5-Native
DEST=$SHARE/hlx/dlls/hlx-dlss
HELIX=${XDG_DATA_HOME:-$HOME/.local/share}/HelixSR # HelixSR's own folder
WORK=$SHARE/helixsr-release
LOCK=$SHARE/hlx/.dlss-setup.lock # held as long as anything of a set-up runs; in it: the process that watches it, its mark
AUTO=0 STATUS= shim= mark=
WHAT='HLX DLSS'
TITLE='Setting up HLX DLSS (one time)'
NOTE='This happens once. The game starts by itself when it is done.'
TIMES=$SHARE/hlx/dlss-setup-times # (kytyps5-setup-progress.py: what the set-up took on this PC)
VULKAN=0 REBUILD=0
case " $* " in *" --rebuild "*) REBUILD=1 ;; esac
case " $* " in *" --vulkan "*)
	VULKAN=1 WHAT='HLX DLSS for Vulkan'
	TITLE='Building HLX DLSS for Vulkan (one time)'
	NOTE=$(python3 "$HERE/kytyps5-setup-progress.py" --words "$TIMES" 2>/dev/null | cut -d'|' -f2) || NOTE=
	NOTE="${NOTE:+This takes $NOTE, once. }The game starts by itself when it is done." ;;
esac

# The progress screen's file: whole lines, written by rename so the screen never reads half of it.
status() {   # status STATE PERCENT TEXT [NOTE [REASON RETRY]]
	[ -n "$STATUS" ] || return 0
	{
		printf 'title=%s\nstate=%s\npercent=%s\ntext=%s\nnote=%s\n' "$TITLE" "$1" "$2" "$3" "${4:-$NOTE}"
		[ -z "${5:-}" ] || printf 'reason=%s\nretry=%s\n' "$5" "$6"
	} > "$STATUS.tmp" && mv -f "$STATUS.tmp" "$STATUS"
}
fail() { # fail REASON [passing]. The reason: a few words for the player, no full stop. passing: it may well be over at the next start
	local retry=start note='The next start tries again.'
	echo "$WHAT was not built: $1" >&2
	# (what failed by itself would fail again, and Vulkan's shaders take 25 minutes before every start: kytyps5-run.sh waits a day)
	[ $REBUILD = 1 ] && [ "${2:-}" != passing ] && retry=day note='It is tried again in a day.'
	status failed -1 "Could not set up $WHAT: $1." "The game starts now without it. $note" "$1" $retry
	exit 1
}
# What a run that was cut off (stopped, killed, power off) leaves half made, and the next one would take for whole:
# HelixSR's temporary Wine prefix, which its setup deletes only at its end ("could not load kernel32.dll"), and a tool
# whose archive is still there, for HelixSR deletes that once it is unpacked. The rest is only in the way.
clean_half_made() {
	local tool
	rm -rf "$HELIX/wineprefix" "$HELIX"/build-cache/*/*.tmp "$WORK/.unpack" "$WORK"/.run.* "$SHARE/hlx/dxc2609-linux.new"
	rm -f "$DEST/helixsr.dll.new" "$WORK"/*/HelixSR/helixsr.dll.tmp
	[ -e "$HELIX/python.tar.gz" ] && rm -rf "$HELIX/python" "$HELIX/python.tar.gz"
	for tool in dxc-win dxc-win-2609; do
		[ -e "$HELIX/$tool.zip" ] && rm -rf "${HELIX:?}/$tool" "$HELIX/$tool.zip"
	done
	return 0
}
# The end of a set-up that has built the DLL: what it holds goes beside it (kytyps5-run.sh reads there whether Vulkan is in it).
put_in_place() { # <HelixSR's folder>
	cp "$1/helixsr_setup.json" "$DEST/helixsr_setup.json.new" 2>/dev/null && mv -f "$DEST/helixsr_setup.json.new" "$DEST/helixsr_setup.json" ||
		rm -f "$DEST/helixsr_setup.json"
	[ $VULKAN = 0 ] || grep -qs '"vulkan": true' "$DEST/helixsr_setup.json" || fail 'HelixSR built no Vulkan shaders'
	echo "HLX DLSS is ready: choose it as the upscaler (launcher, or the in-game menu)."
	status done 100 "$WHAT is ready."
}
cleanup() {
	[ -n "${KYTY_HELIX_SETUP:-}" ] && return 0 # (the process that watches this one does it)
	[ -n "$shim" ] && rm -rf -- "$shim"
	[ "$(cat "$STATUS.pid" 2>/dev/null)" = $$ ] && rm -f -- "$STATUS.pid"
	return 0
}
trap cleanup EXIT
# Ends everything that has this mark in its environment, whatever session or group it is in.
kill_marked() { # <mark>
	local i pids
	for i in {1..100}; do
		pids=$(grep -lzsFx "KYTY_HELIX_SETUP=$1" /proc/[0-9]*/environ | tr -dc '0-9\n') || true
		[ -n "$pids" ] || return 0
		kill -KILL $pids 2>/dev/null || true
		sleep 0.1
	done
	echo "still running after 10 s: $(tr '\n' ' ' <<< "$pids")"
}
# The lock is inherited by all that a set-up starts. So one whose watching process was killed holds it still: that one is ended by its mark.
# Else somebody's set-up runs, and this one goes.
lock_setup() {
	local other='' its_mark=''
	mkdir -p "$SHARE/hlx/logs" "$WORK"
	exec 8<>"$LOCK"
	if ! flock -n 8; then
		read -r other its_mark < "$LOCK" || true
		if [ -n "$its_mark" ] && ! grep -qs kytyps5-setup-helix-dlss "/proc/$other/cmdline"; then
			echo "== $(date) a set-up is left whose watching process ($other) is gone: ended"
			kill_marked "$its_mark"
		fi
		if ! flock -w 2 8; then
			echo "HLX DLSS is being set up already (process $other)." >&2
			[ "$(cat "$STATUS.pid" 2>/dev/null)" = "$other" ] ||
				status failed -1 'HLX DLSS is being set up already.' 'The game starts now without it. The next start tries again.' 'another set-up of it runs' start
			exit 4
		fi
	fi
	echo "$$ $mark" > "$LOCK"
}

# --auto: this process only watches, so that a stop is taken at once whatever goes on. The work is done by a second one
# of this script, with a mark in its environment that everything inherits which it starts: Wine's server and services
# leave the process group and the session, and are found by it.
if [ "${1:-}" = --auto ] && [ -z "${KYTY_HELIX_SETUP:-}" ]; then
	mark=$$.$(date +%s%N) worker=
	[ "${2:-}" = --status ] && STATUS=${3:-}
	stop() {
		trap '' TERM INT HUP
		echo "== $(date) set-up stopped on request"
		kill_marked "$mark"
		# (its last steps were being done at that moment, or were done: then nothing was stopped)
		if [ "$DEST/helixsr.dll" -nt "$shim/began" ]; then
			grep -qsx state=done "$STATUS" || put_in_place "$(ls -d "$WORK"/HelixSR-*/ | sort | tail -1)" || true
			exit 0
		fi
		clean_half_made
		TITLE="$WHAT is not set up"
		status cancelled -1 'Stopped. It is tried again at the next game start.' 'The game starts now without it.' || true
		exit 3
	}
	mkdir -p "$SHARE/hlx/logs"
	exec >>"$SHARE/hlx/logs/helix-dlss-setup.log" 2>&1 </dev/null
	lock_setup
	clean_half_made
	shim=$(mktemp -d "$WORK/.run.XXXXXXXX")
	touch "$shim/began"
	trap stop TERM INT HUP
	# (who runs: kytyps5-run.sh and the Decky plugin show and stop a set-up either of them started)
	[ -n "$STATUS" ] && echo $$ > "$STATUS.pid"
	KYTY_HELIX_SETUP=$mark KYTY_HELIX_TMP=$shim "$HERE/$(basename "$0")" "$@" &
	worker=$!
	rc=0
	wait "$worker" || rc=$?
	trap '' TERM INT HUP
	kill_marked "$mark" # (Wine's server stays for some seconds by itself)
	[ $rc = 0 ] && exit 0
	clean_half_made
	[ -n "$STATUS" ] && grep -qsx state=failed "$STATUS" && exit 1
	[ $rc = 137 ] && fail 'it was ended from outside' passing
	fail "it ended by itself (status $rc)"
fi
if [ "${1:-}" = --auto ]; then
	AUTO=1
	shift
	if [ "${1:-}" = --status ]; then STATUS=$2; shift 2; fi
	LOGF=$SHARE/hlx/logs/helix-dlss-setup.log
	START=$(wc -l < "$LOGF")
	echo "== $(date) automatic set-up: $WHAT"
	set -- --yes "$@"
	# HelixSR would offer to install numpy with sudo: never from here (its portable Python instead, ~67 MB once)
	python3 -c 'import numpy' 2>/dev/null || export HELIXSR_FORCE_PORTABLE=1
	shim=$KYTY_HELIX_TMP
else
	lock_setup
	clean_half_made
	shim=$(mktemp -d "$WORK/.run.XXXXXXXX")
	touch "$shim/began"
fi
status running -1 'Preparing...'

# The HelixSR release: the AppImage's copy next to this script, else the helixsr package's (as kytyps5-run.sh).
ZIP=$(ls "$HERE"/helixsr/HelixSR-*.zip 2>/dev/null | sort | tail -1 || true)
[ -n "$ZIP" ] || ZIP=$(ls /usr/share/helixsr/HelixSR-*.zip 2>/dev/null | sort | tail -1 || true)
[ -n "$ZIP" ] || fail "HelixSR's release is not on this PC"
NAME=$(basename "$ZIP" .zip)

# Proton 11.0 runs the setup's shader compiler (the same choice as kytyps5-run.sh's HLX helper).
WINE=
for p in "${KYTY_HLX_PROTON:-}" /usr/share/steam/compatibilitytools.d/proton-cachyos-native-bc250/files \
         "$HOME/.local/share/Steam/steamapps/common/Proton 11.0/files"; do
	[ -n "$p" ] && [ -x "$p/bin/wine" ] && { WINE=$p/bin/wine; break; }
done
[ -n "$WINE" ] || fail 'Proton 11.0 is not installed'

REL=$WORK/$NAME
if [ ! -x "$REL/helixsr-setup.sh" ]; then
	status running -1 'Unpacking HelixSR...'
	mkdir -p "$WORK"
	# Unpacked beside and moved in whole: an interrupted unpack is never taken for a complete one.
	python3 -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])' "$ZIP" "$WORK/.unpack" ||
		fail "HelixSR's release could not be unpacked"
	chmod +x "$WORK/.unpack/$NAME/helixsr-setup.sh" "$WORK/.unpack/$NAME/helixsr-uninstall.sh"
	find "$WORK/.unpack/$NAME/setup" -type f \( -name '*.sh' -o -name 'launch_synth' \) -exec chmod +x {} +
	rm -rf "$REL"
	mv "$WORK/.unpack/$NAME" "$REL"
	rm -rf "$WORK/.unpack"
fi

# $shim, a folder for this run and gone with it, on the drive whose room was looked at: Proton's wine for HelixSR to find, and its
# temporary files (NVIDIA's DLL, the shaders so far), which it deletes only when it gets to its end.
ln -s "$WINE" "$shim/wine"
mkdir -p "$shim/tmp"
export TMPDIR=$shim/tmp

# --vulkan: HelixSR compiles its Vulkan kernels with the native Linux DXC 1.9.2609, which crashes on the five largest
# and leaves 20 of 245 out (see kytyps5-dxc-vk). HelixSR takes that DXC from $XDG_CACHE_HOME/helixsr-setup/
# dxc2609-linux/bin/dxc, so for its run XDG_CACHE_HOME names a folder of ours whose bin/dxc runs kytyps5-dxc-vk, which
# runs the real one: HelixSR's own download when there, else fetched here from the URL HelixSR names and checked
# against the SHA-256 HelixSR checks. Without kytyps5-dxc-vk, that DXC or spirv-opt, HelixSR builds as by itself.
VKENV=()
if [ $VULKAN = 1 ]; then
	wrapper=
	for w in "$HERE/kytyps5-dxc-vk" /usr/lib/kytyps5-native/kytyps5-dxc-vk; do [ -x "$w" ] && { wrapper=$w; break; }; done
	real=${XDG_CACHE_HOME:-$HOME/.cache}/helixsr-setup/dxc2609-linux
	if [ ! -x "$real/bin/dxc" ]; then
		real=$SHARE/hlx/dxc2609-linux
		[ -x "$real/bin/dxc" ] || python3 -c '
import ast, hashlib, io, shutil, sys, tarfile, urllib.request
from pathlib import Path
url = sha = None
for node in ast.parse(Path(sys.argv[1]).read_text()).body:
    if isinstance(node, ast.Assign) and any(getattr(t, "id", "") == "DXC2609_LINUX" for t in node.targets):
        url, sha = ast.literal_eval(node.value)
if not url:
    sys.exit("HelixSR names no Linux DXC")
print("downloading the Linux DirectX Shader Compiler HelixSR uses for Vulkan (13 MB): " + url, flush=True)
data = urllib.request.urlopen(url, timeout=120).read()
if not hashlib.sha256(data).hexdigest().startswith(sha):
    sys.exit("the Linux DirectX Shader Compiler download is not the file HelixSR expects")
done, out = Path(sys.argv[2]), Path(sys.argv[2] + ".new")  # (moved in whole, as above)
with tarfile.open(fileobj=io.BytesIO(data)) as t:
    for m in t.getmembers():
        name = m.name.lstrip("./")
        if m.isfile() and (name == "bin/dxc" or name.startswith("lib/libdxcompiler")):
            (out / name).parent.mkdir(parents=True, exist_ok=True)
            (out / name).write_bytes(t.extractfile(m).read())
            (out / name).chmod(0o755)
shutil.rmtree(done, ignore_errors=True)
out.rename(done)
' "$REL/setup/helixsr_setup.py" "$real" || true
	fi
	spv=
	[ -x "$HERE/hlx/spirv/spirv-opt" ] && spv=$HERE/hlx/spirv
	if [ -n "$wrapper" ] && [ -x "$real/bin/dxc" ] && { [ -n "$spv" ] || command -v spirv-opt >/dev/null; }; then
		vkc=$SHARE/hlx/vulkan-compiler
		mkdir -p "$vkc/helixsr-setup/dxc2609-linux/bin" "$SHARE/hlx/logs"
		printf '#!/bin/bash\nKYTY_DXC_VK_REAL=%q KYTY_SPIRV_DIR=%q KYTY_DXC_VK_LOG=%q exec %q "$@"\n' \
			"$real/bin/dxc" "$spv" "$SHARE/hlx/logs/helix-dlss-vulkan.log" "$wrapper" > "$vkc/helixsr-setup/dxc2609-linux/bin/dxc"
		chmod +x "$vkc/helixsr-setup/dxc2609-linux/bin/dxc"
		VKENV=(XDG_CACHE_HOME="$vkc")
		echo "== $(date) Vulkan kernels through kytyps5-dxc-vk" >> "$SHARE/hlx/logs/helix-dlss-vulkan.log"
	else
		echo "note: HelixSR builds its Vulkan kernels by itself (no kytyps5-dxc-vk, Linux DXC or spirv-opt): 20 are left out"
	fi
fi
if [ $AUTO = 0 ]; then
	echo "HelixSR's setup will ask before downloading NVIDIA's DLSS DLL. When it shows a list of PC games at the"
	echo "end, press Enter on an empty line: KytyPS5-Native does not need HelixSR in any PC game."
	echo
	PATH="$shim:$PATH" env "${VKENV[@]}" "$REL/helixsr-setup.sh" --no-fg "$@" || true
else
	status running 0 'Downloading and building (a few minutes)...'
	# HelixSR's own progress lines ("[helixsr-setup] [###---]  25%  0:22  starting the shader compiler", curl's
	# \r updates) go to the log and, with the time left, to the progress screen.
	set +e
	PATH="$shim:$PATH" PYTHONUNBUFFERED=1 env "${VKENV[@]}" timeout "$([ $VULKAN = 1 ] && echo 120m || echo 45m)" \
		"$REL/helixsr-setup.sh" --no-fg "$@" 2>&1 |
		{ STATUS=$STATUS TITLE=$TITLE NOTE=$NOTE VULKAN=$VULKAN TIMES=$TIMES python3 -u "$HERE/kytyps5-setup-progress.py" || { echo "The progress reader stopped: the build goes on without progress." >&2; cat; }; }
	helix_rc=${PIPESTATUS[0]}
	set -e
fi

# The ZIP's helixsr.dll holds only code; the built one carries the network (several times larger). One of a build before this
# one is still there when a rebuild fails.
DLL=$REL/HelixSR/helixsr.dll
if [ -f "$DLL" ] && [ "$(stat -c %s "$DLL")" -ge 20000000 ] && { [ $REBUILD = 0 ] || [ "$DLL" -nt "$shim/began" ]; }; then
	mkdir -p "$DEST"
	cp -p "$REL/HelixSR/helixsr.ini" "$DEST/"
	cp "$DLL" "$DEST/helixsr.dll.new"
	sync "$DEST/helixsr.dll.new" # (a power cut after the rename would leave a DLL that looks built)
	mv -f "$DEST/helixsr.dll.new" "$DEST/helixsr.dll"
	put_in_place "$REL"
	exit 0
fi
if [ $AUTO = 1 ]; then
	# Why, from this run's lines. A download's error counts only when no shader was compiled after it: then it was got over.
	said() { tail -n "+$((START + 1))" "$LOGF" | tr '\r' '\n' | awk -v why="$1" '{ l = tolower($0) } l ~ why { n = 1 } l ~ /starting the shader compiler|shaders [0-9]+\// { n = 0 } END { exit !n }'; }
	[ "$helix_rc" = 124 ] && fail "it took longer than $([ $VULKAN = 1 ] && echo 2 hours || echo 45 minutes)"
	tail -n "+$((START + 1))" "$LOGF" | grep -q -i 'no space left on device' && fail 'the drive is full'
	said 'could not resolve|name resolution|name or service not known|network is unreachable|no route to host|failed to connect|connection (timed out|refused|reset)|operation timed out|urlopen error timed out' &&
		fail 'no connection to a download' passing
fi
fail 'HelixSR stopped with an error'

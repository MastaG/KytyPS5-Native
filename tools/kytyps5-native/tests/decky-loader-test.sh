#!/bin/bash
# kytyps5-decky.py disable / enable and Decky's service: the real script with a fake systemctl and sudo (the service's state
# is a file) and no Decky to talk to. Checks: stopped and started through sudo -n; refused (stays on, nothing left behind); a
# service that was down before is not started; keep-plugins (a name, *) and an install of the plugin keep it on; a start that
# fails is tried again; a game that ended badly; a Decky systemd does not know.
# Usage: bash tools/kytyps5-native/tests/decky-loader-test.sh
# Needs bash, python3, flock. Works in a temp dir. Exit status 0 when every check passed.
set -u
SRC=$(cd "$(dirname "$0")/.." && pwd)/kytyps5-decky.py
FAILS=0
check() { # <name> <shell condition>
	if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; FAILS=$((FAILS + 1)); sed 's/^/     /' "$T/out"; fi
}
setup() { # <service state: active, inactive, unknown>
	T=$(mktemp -d /tmp/kyty-decky-test.XXXXXX); S=$T/share/KytyPS5-Native; C=$T/config/KytyPS5-Native
	mkdir -p "$T/stub" "$S" "$C"; echo "$1" > "$T/unit"; : > "$T/calls"
	cat > "$T/stub/systemctl" << EOF
#!/bin/bash
u=\$(cat "$T/unit")
if [ "\$1" = show ]; then
	[ "\$u" = unknown ] && { echo LoadState=not-found; echo ActiveState=inactive; exit 0; }
	echo LoadState=loaded; echo "ActiveState=\$u"; exit 0
fi
[ -n "\${AS_ROOT:-}" ] || { echo "Access denied" >&2; exit 1; }
echo "\$2" >> "$T/calls"
[ -e "$T/broken" ] && { echo "Job failed" >&2; exit 1; }
case \$2 in stop) echo inactive > "$T/unit" ;; start) echo active > "$T/unit" ;; esac
EOF
	printf '#!/bin/bash\n[ "$1" = -n ] && shift\n[ -e "%s/nosudo" ] && { echo "sudo: a password is required" >&2; exit 1; }\nAS_ROOT=1 exec "$@"\n' "$T" > "$T/stub/sudo"
	chmod +x "$T/stub/"*
}
run() { # <command>: port 9 answers nobody, and one try is enough here
	sed 's/for _ in range(10):/for _ in range(1):/; s/await asyncio.sleep(1)/pass/' "$SRC" > "$T/decky.py"
	env -i HOME="$T" PATH="$T/stub:$PATH" XDG_DATA_HOME="$T/share" XDG_CONFIG_HOME="$T/config" KYTYPS5_DECKY_URL=http://127.0.0.1:9 \
		python3 "$T/decky.py" "$1" > "$T/out" 2>&1; RC=$?
}
is() { [ "$(cat "$T/unit")" = "$1" ]; }
calls() { [ "$(paste -sd' ' "$T/calls")" = "$1" ]; }
end() { rm -rf "$T"; }

setup active; run disable
check "stopped through sudo -n" 'is inactive && calls stop && [ -e "$S/decky-loader-stopped" ] && [ $RC = 0 ]'
run disable; check "a second launch after a bad end leaves it down" 'is inactive && calls stop && [ -e "$S/decky-loader-stopped" ]'
run enable; check "started again" 'is active && calls "stop start" && [ ! -e "$S/decky-loader-stopped" ]'
run enable; check "a second enable does nothing to it" 'calls "stop start"'; end

setup active; touch "$T/nosudo"; run disable
check "refused: stays on, no mark, the plugins are asked instead" 'is active && [ ! -e "$S/decky-loader-stopped" ] && grep -q "stays on (sudo: a password" "$T/out" && grep -q "not reachable" "$T/out" && [ $RC = 0 ]'; end

setup inactive; run disable; run enable
check "down before: not touched, nobody waited for" 'is inactive && calls "" && [ ! -s "$T/out" ]'; end

for keep in SomePlugin KytyPS5-Native '*'; do
	setup active; echo "$keep" > "$C/keep-plugins"; run disable; check "keep-plugins $keep: stays on" 'is active && calls ""'; end
done
setup active; echo '# a comment' > "$C/keep-plugins"; run disable; check "keep-plugins with a comment only: stopped" 'is inactive'; end

setup active; flock -s "$S/plugin-busy.lock" sleep 30 & sleep 0.5; run disable
check "the plugin installs something: stays on" 'is active && calls "" && grep -q "installing something" "$T/out"'
kill %1; pkill -P $! 2> /dev/null; wait 2> /dev/null; end
setup active; touch "$S/plugin-busy.lock"; run disable; check "its lock file alone does not count" 'is inactive'; end

setup active; run disable; touch "$T/broken"; run enable
check "a start that fails is said and kept" 'is inactive && [ -e "$S/decky-loader-stopped" ] && grep -q "did not start (Job failed)" "$T/out" && [ $RC = 0 ]'
rm "$T/broken"; run enable; check "and tried again" 'is active && [ ! -e "$S/decky-loader-stopped" ]'; end

setup active; echo '["Other"]' > "$S/plugins-disabled.json"; run disable; run enable
check "plugins an older launch turned off are kept for a Decky that answers" 'is active && grep -q Other "$S/plugins-disabled.json"'; end

setup unknown; run disable; check "a Decky systemd does not know: asked as before" 'calls "" && grep -q "not reachable" "$T/out" && [ ! -e "$S/decky-loader-stopped" ]'; end

echo "$FAILS failed"; [ $FAILS = 0 ]

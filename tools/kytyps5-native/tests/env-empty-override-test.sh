#!/bin/bash
# End-to-end test for explicit empty env-file overrides in kytyps5-run.sh.
set -euo pipefail
SRC=$(cd "$(dirname "$0")/.." && pwd)/kytyps5-run.sh
FAILS=0

check() {
	if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; FAILS=$((FAILS + 1)); fi
}

setup() {
	T=$(mktemp -d /tmp/kyty-env-empty-test.XXXXXX)
	C=$T/config/KytyPS5-Native
	S=$T/share/KytyPS5-Native
	mkdir -p "$T/bin/title-defaults" "$T/stub" "$T/home" "$T/game/sce_sys" "$C/env"
	cp -p "$SRC" "$T/bin/kytyps5-run.sh"
	printf '{"titleId": "TEST00001", "contentVersion": "01.000.000"}\n' > "$T/game/sce_sys/param.json"
	cat > "$T/bin/title-defaults/TEST00001.json" << 'JSON'
{
  "env": {
    "KYTY_HOST_CPUS": "12,13",
    "KYTY_AVPLAYER_THREADS": "16"
  },
  "env_16cpu": {
    "KYTY_APR_LATE": "0-7:1000"
  },
  "env_stock_kernel": {
    "KYTY_NATIVE_GPU_CHUNK_DW": "16384",
    "KYTY_NATIVE_GPU_CHUNK_STREAM": "0"
  }
}
JSON
	cat > "$T/bin/kyty_emulator" << EOF
#!/bin/bash
[ "\${1:-}" = --zar-cat ] && exit 1
env > "$T/emu.env"
exit 0
EOF
	printf '#!/bin/sh\ncase "$*" in *show*) echo 0 ;; esac\nexit 0\n' > "$T/stub/systemctl"
	printf '#!/bin/sh\nexit 0\n' > "$T/stub/systemd-run"
	printf '#!/bin/sh\nexit 0\n' > "$T/stub/xprop"
	printf 'import sys\n' > "$T/bin/kytyps5-decky.py"
	chmod +x "$T/bin/kyty_emulator" "$T/stub/"*
}

env_val() {
	python3 -c '
import sys
path, key = sys.argv[1], sys.argv[2]
for line in open(path):
    k, eq, v = line.rstrip("\n").partition("=")
    if eq and k == key:
        print("SET:" + v)
        sys.exit(0)
print("UNSET")
' "$T/emu.env" "$1"
}

run_case() {
	( cd "$T/bin" && exec env -i HOME="$T/home" PATH="$T/stub:$PATH" XDG_CONFIG_HOME="$T/config" XDG_DATA_HOME="$T/share" \
		KYTYPS5_SCREEN=1920x1080 "$@" ./kytyps5-run.sh "$T/game" --keep-steam < /dev/null > "$T/out" 2>&1 )
}

echo "== empty overrides suppress title-defaults & env-default, keep safety & menu parity"
setup
cat > "$C/env/TEST00001" << 'ENV'
KYTY_HOST_CPUS=
KYTY_AVPLAYER_THREADS=
KYTY_APR_LATE=
KYTY_NATIVE_GPU_VA_DEFER=
KYTY_NATIVE_GPU_CHUNK=
KYTY_NATIVE_GPU_CHUNK_STREAM=
KYTY_MENU_PAUSE=
KYTY_DUP_EMPTY_THEN_VAL=
KYTY_DUP_EMPTY_THEN_VAL=kept
KYTY_DUP_VAL_THEN_EMPTY=drop
KYTY_DUP_VAL_THEN_EMPTY=
ENV
cat > "$C/env-default" << 'ENV'
KYTY_AVPLAYER_THREADS=1
KYTY_DUP_VAL_THEN_EMPTY=from_default
KYTY_MENU_PAUSE=0
ENV
run_case _env_empty=KYTY_FAKE _env_empty_keys=KYTY_FAKE
check "KYTY_HOST_CPUS stays empty" '[ "$(env_val KYTY_HOST_CPUS)" = "SET:" ]'
check "KYTY_AVPLAYER_THREADS stays empty (not 16 or 1)" '[ "$(env_val KYTY_AVPLAYER_THREADS)" = "SET:" ]'
check "KYTY_DUP_VAL_THEN_EMPTY stays empty" '[ "$(env_val KYTY_DUP_VAL_THEN_EMPTY)" = "SET:" ]'
check "KYTY_DUP_EMPTY_THEN_VAL keeps last value" '[ "$(env_val KYTY_DUP_EMPTY_THEN_VAL)" = "SET:kept" ]'
check "KYTY_MENU_PAUSE still takes env-default=0" '[ "$(env_val KYTY_MENU_PAUSE)" = "SET:0" ]'
check "KYTY_EVERY_GAME_OVERRIDDEN excludes empty MENU_PAUSE" '[ "$(env_val KYTY_EVERY_GAME_OVERRIDDEN)" = "SET:" ]'
check "no _env_empty leak" '[ "$(env_val _env_empty)" = "UNSET" ]'
check "no _env_empty_keys leak" '[ "$(env_val _env_empty_keys)" = "UNSET" ]'
check "no _env_name leak" '[ "$(env_val _env_name)" = "UNSET" ]'
check "no _env_val leak" '[ "$(env_val _env_val)" = "UNSET" ]'
check "no ENV_FILE_KEYS leak" '[ "$(env_val ENV_FILE_KEYS)" = "UNSET" ]'
if [ -d /sys/module/amdgpu/parameters ] && [ ! -e /sys/module/amdgpu/parameters/bc250_va_defer_tlb_flush ]; then
	check "stock kernel VA_DEFER=0" '[ "$(env_val KYTY_NATIVE_GPU_VA_DEFER)" = "SET:0" ]'
	check "stock kernel CHUNK=off" '[ "$(env_val KYTY_NATIVE_GPU_CHUNK)" = "SET:off" ]'
	check "stock kernel CHUNK_STREAM=0" '[ "$(env_val KYTY_NATIVE_GPU_CHUNK_STREAM)" = "SET:0" ]'
fi
rm -rf "$T"

echo "== inherited _env_empty_keys ignored without env file"
setup
rm -f "$C/env/TEST00001"
run_case _env_empty_keys=KYTY_HOST_CPUS KYTY_HOST_CPUS=
check "inherited empty without env file still gets title default" '[ "$(env_val KYTY_HOST_CPUS)" = "SET:12,13" ]'
rm -rf "$T"

echo "== FIFO env file does not hang"
setup
rm -f "$C/env/TEST00001"
mkfifo "$C/env/TEST00001"
timeout 5 bash -c "cd '$T/bin' && exec env -i HOME='$T/home' PATH='$T/stub:$PATH' XDG_CONFIG_HOME='$T/config' XDG_DATA_HOME='$T/share' KYTYPS5_SCREEN=1920x1080 ./kytyps5-run.sh '$T/game' --keep-steam < /dev/null > '$T/out' 2>&1"
check "FIFO launch finished" '[ -f "$T/emu.env" ]'
rm -rf "$T"

echo "== duplicate huge identifiers + helper name collision do not trigger E2BIG or skip setup"
setup
big1=$(printf 'A%.0s' $(seq 1 66000))
big2=$(printf 'B%.0s' $(seq 1 66000))
printf '_env_empty_keys=ignored\n_env_name=bad\n_env_val=bad\n%s=\n%s=\n' "$big1" "$big2" > "$C/env/TEST00001"
run_case
check "huge identifier launch finished cleanly with setup active" '[ -f "$T/emu.env" ] && [ "$(env_val "$big1")" = "SET:" ] && [ "$(env_val "$big2")" = "SET:" ] && [ "$(env_val KYTY_HOST_CPUS)" = "SET:12,13" ] && [ "$(env_val _env_empty_keys)" = "UNSET" ]'
rm -rf "$T"

if [ "$FAILS" -ne 0 ]; then
	echo "FAILED: $FAILS checks"
	exit 1
fi
echo "ENV_EMPTY_OVERRIDE_TEST_ALL_PASS"

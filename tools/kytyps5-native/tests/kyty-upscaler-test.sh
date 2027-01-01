#!/bin/bash
# kytyps5-run.sh: FSR 3.1.6 (Kyty) gets what HLX gets at the profile's composite (kyty_upscaler: HLX or fsr3): title-defaults'
# render preset and output, the shipped render preset patch, the HLX output sizes for the menu, and the HDR check (a
# profile without an HDR composite keeps the game's own TAA). Runs the real script with a fake kyty_emulator that keeps
# the environment it was started with, a test title (TEST00001), its title-defaults and a profile with a render preset
# patch and a composite. Checks for fsr3 and hlx_fsr4 from title-defaults (no HLX helper here, so hlx_fsr4 falls back to
# the game's own, as before), the game's own, fsr3 from the menu file, and fsr3 in HDR from title-defaults and from the
# env file (the player's choice, kept).
# PPSA26344 (its profile maps the game's table of render sizes): the menu's default preset is the one this start runs with
# (gaps.md G14).
# PPSA38500's test copy with FSR 3.1: the Render resolution line picks the startup preset (gaps.md G39).
# A choice of the menu file that another one is in the way of (I109): the start is the one without it.
# Usage: bash tools/kytyps5-native/tests/kyty-upscaler-test.sh [kytyps5-run.sh]   (default: the one beside tests/)
# Needs bash, python3, flock. Works in a temp dir; systemctl, systemd-run and xprop are stubs. Exit status 0 when every
# check passed.
set -u
SRC=${1:-$(cd "$(dirname "$0")/.." && pwd)/kytyps5-run.sh}
PROFILES=$(cd "$(dirname "$SRC")/../.." && pwd)/beta/title-profiles
FAILS=0
ID=TEST00001
check() { # <name> <shell condition>
	if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; FAILS=$((FAILS + 1)); echo "     env:"; grep -E "KYTY_(UPSCAL|RENDER_PRESET|MENU_OUTPUT)" "$T/emu-env" 2> /dev/null | sed 's/^/     /'; fi
}
envv() { sed -n "s/^$1=//p" "$T/emu-env" 2> /dev/null; } # <name>: its value at the emulator's start ("" when unset)

# setup <title-defaults upscaler> <hdr 0|1> [env lines...]   (ID: the test title, TEST00001 unless set; LINES_OF_GAME: the
# height it renders at by itself, as its profile says; empty: not known)
LINES_OF_GAME=
setup() {
	T=$(mktemp -d /tmp/kyty-upscaler-test.XXXXXX)
	C=$T/config/KytyPS5-Native
	mkdir -p "$T/bin/title-defaults" "$T/bin/title-profiles" "$T/stub" "$T/home" "$T/game/sce_sys" "$C/env" "$C/menu"
	cp -p "$SRC" "$T/bin/kytyps5-run.sh"
	printf '{"titleId": "%s", "contentVersion": "01.000.000"}\n' "$ID" > "$T/game/sce_sys/param.json"
	printf 'EBOOT' > "$T/game/eboot.bin"
	printf '{"upscaler": "%s", "upscale_preset": "performance", "upscale_output": "2560x1440"}\n' "$1" > "$T/bin/title-defaults/$ID.json"
	local own=${LINES_OF_GAME:+"\"game_lines\": $LINES_OF_GAME, "}
	cat > "$T/bin/title-profiles/$ID-01.000.000.json" << EOF
{"schema": "kyty-upscaler-profile", "game": {"title_id": "$ID", "version": "01.000.000"},
 "runtime": {"taa": {"startup_render_presets": {$own"patch": "$ID-render-<preset>.json"},
                     "upscale_composite": {"shader_hash": "0123456789abcdef"}}}}
EOF
	for p in dlaa ultra_quality quality balanced performance ultra_performance; do
		printf '{"mods": []}\n' > "$T/bin/title-profiles/$ID-render-$p.json"
	done
	if [ $# -gt 2 ]; then printf '%s\n' "${@:3}" > "$C/env/$ID"; fi
	printf '#!/bin/bash\n[ "${1:-}" = --zar-cat ] && exit 1\nfor a; do [ "$a" = --game ] && env > %q; done\nexit 0\n' "$T/emu-env" > "$T/bin/kyty_emulator"
	printf '#!/bin/sh\ncase "$*" in *show*) echo 0 ;; esac\nexit 0\n' > "$T/stub/systemctl"
	printf '#!/bin/sh\nexit 0\n' > "$T/stub/systemd-run"
	printf '#!/bin/sh\necho "GAMESCOPE_DISPLAY_HDR_ENABLED(CARDINAL) = %s"\n' "$2" > "$T/stub/xprop"
	printf 'import sys\n' > "$T/bin/kytyps5-decky.py"
	chmod +x "$T/bin/kyty_emulator" "$T/stub/"*
}
run() {
	( cd "$T/bin" && exec env -i HOME="$T/home" PATH="$T/stub:$PATH" XDG_CONFIG_HOME="$T/config" XDG_DATA_HOME="$T/share" \
		XDG_RUNTIME_DIR="$T" GAMESCOPE_WAYLAND_DISPLAY=gamescope-test KYTYPS5_SCREEN=1920x1080 \
		./kytyps5-run.sh "$T/game" --keep-steam < /dev/null > "$T/out" 2>&1 )
}
patch_is() { [ "$(basename "$(envv KYTY_RENDER_PRESET_PATCH)")" = "$ID-render-$1.json" ]; }

echo "== title-defaults fsr3"
setup fsr3 0
run
check "started" '[ -s "$T/emu-env" ]'
check "upscaler fsr3" '[ "$(envv KYTY_UPSCALER)" = fsr3 ]'
check "title-defaults preset" '[ "$(envv KYTY_UPSCALE_PRESET)" = performance ]'
check "title-defaults output" '[ "$(envv KYTY_UPSCALE_OUTPUT)" = 1440 ]'
check "preset patch applied" 'patch_is performance'
check "HLX output sizes offered" '[ "$(envv KYTY_MENU_OUTPUT_HLX)" = 1800,1440,1080 ]'
check "menu default preset" '[ "$(envv KYTY_MENU_RENDER_DEFAULT)" = performance ]'
rm -rf "$T"

echo "== title-defaults hlx_fsr4 without the HLX helper: the game's own (unchanged)"
setup hlx_fsr4 0
run
check "upscaler game" '[ "$(envv KYTY_UPSCALER)" = game ]'
check "no preset, no output, no patch" '[ -z "$(envv KYTY_UPSCALE_PRESET)$(envv KYTY_UPSCALE_OUTPUT)$(envv KYTY_RENDER_PRESET_PATCH)" ]'
check "fallback reported (G47)" '[ "$(envv KYTY_FALLBACKS)" = "upscaler|HLX FSR 4.1.2 Lite|Game|Its files are missing on this PC|off|game|files_missing" ]'
check "fallback notice" 'grep -q "^KYTY_NOTICE_TITLE=.*Upscaler: Game$" "$T/emu-env" && grep -q "^KYTY_NOTICE_TEXT=.*Not HLX FSR 4.1.2 Lite: files missing$" "$T/emu-env"'
check "fallback logged, with the cause" 'grep -rq "upscaler: asked HLX FSR 4.1.2 Lite, running Game: Its files are missing on this PC (no HLX helper (hlx/hlx_server.exe.so))" "$T/out" "$T/share" 2> /dev/null'
check "the menu greys HLX: KYTY_HLX_MISSING" '[ "$(envv KYTY_HLX_MISSING)" = missing:hlx_helper ]'
rm -rf "$T"

echo "== a profile and no title-defaults file: the HLX set-up runs all the same (G107)"
setup hlx_fsr4 0 KYTY_UPSCALER=hlx_fsr4
rm -f "$T/bin/title-defaults/$ID.json"
run
check "set-up tried, its failure said" '[ "$(envv KYTY_HLX_MISSING)" = missing:hlx_helper ] && [ "$(envv KYTY_FALLBACKS)" = "upscaler|HLX FSR 4.1.2 Lite|Game|Its files are missing on this PC|off|game|files_missing" ]'
rm -rf "$T"
echo "== a PSSR route, no profile and no title-defaults file: set up too"
ID=PPSA07631
setup game 0
rm -f "$T/bin/title-defaults/$ID.json" "$T/bin/title-profiles/"*.json
cp "$PROFILES/$ID-"*.pssr.json "$T/bin/title-profiles/"
printf '{"titleId": "%s", "contentVersion": "01.005.002"}\n' "$ID" > "$T/game/sce_sys/param.json"
run
check "set-up tried" '[ "$(envv KYTY_HLX_MISSING)" = missing:hlx_helper ]'
printf 'KYTY_UPSCALER=fsr3\n' > "$C/menu/$ID"
run
check "a Kyty upscaler implies the route, for it has no other way here" '[ "$(envv KYTY_PSSR_BASE)" = 1 ]'
printf '{' > "$(ls "$T/bin/title-profiles/"*.pssr.json)"
run
check "a file cut short: no route" '[ -z "$(envv KYTY_PSSR_BASE)" ]'
check "and said" 'grep -q "pssr.json cannot be read: no PSSR route" "$T/share/KytyPS5-Native/logs/$ID.log"'
rm -rf "$T"
ID=TEST00001
echo "== a title-defaults file that is not JSON: said in the log, the helper set up all the same"
setup hlx_fsr4 0 KYTY_UPSCALER=hlx_fsr4
printf '{"upscaler": ' > "$T/bin/title-defaults/$ID.json"
run
check "said" 'grep -rq "$ID.json is not readable JSON" "$T/out" "$T/share" 2> /dev/null'
check "set-up tried" '[ "$(envv KYTY_HLX_MISSING)" = missing:hlx_helper ]'
rm -rf "$T"
echo "== KYTY_HLX_HOME set by hand without a Proton: not offered"
setup hlx_fsr4 0 KYTY_UPSCALER=hlx_fsr4
mkdir -p "$T/hlx/helper"; : > "$T/hlx/helper/hlx_server.exe.so"; printf 'KYTY_HLX_HOME=%s\n' "$T/hlx" >> "$C/env/$ID"
run
check "the menu greys HLX: no Proton" '[ "$(envv KYTY_HLX_MISSING)" = missing:proton ] && [ "$(envv KYTY_UPSCALER)" = game ]'
check "said what to do" 'envv KYTY_FALLBACKS | grep -q "|Proton 11.0 is missing. Install it from Steam|off|game|no_proton$"'
rm -rf "$T"
echo "== neither a profile nor a title-defaults file: nothing set up, nothing said"
setup game 0
rm -f "$T/bin/title-defaults/$ID.json" "$T/bin/title-profiles/"*.json
run
check "started, no HLX lines" '[ -s "$T/emu-env" ] && [ -z "$(envv KYTY_HLX_MISSING)$(envv KYTY_FALLBACKS)$(envv KYTY_UPSCALER)" ]'
rm -rf "$T"

echo "== no fallback: empty list (G47)"
setup fsr3 0
run
check "KYTY_FALLBACKS empty" '[ -z "$(envv KYTY_FALLBACKS)" ] && grep -q "^KYTY_FALLBACKS=$" "$T/emu-env"'
rm -rf "$T"

echo "== PSSR source on a game without a PSSR route, and output 1080 with FSR 3.1 on a game that takes neither (G47)"
setup fsr3 0 KYTY_IMAGE_SOURCE=pssr KYTY_UPSCALE_OUTPUT=1080
sed -i 's/"upscale_composite": {[^}]*}/"none": {}/' "$T/bin/title-profiles/$ID-01.000.000.json"
run
check "two fallbacks" '[ "$(envv KYTY_FALLBACKS | tr ";" "\n" | cut -d"|" -f1 | tr "\n" " ")" = "source output " ]'
check "PS5 Pro to PS5" 'envv KYTY_FALLBACKS | grep -q "source|PS5 Pro|PS5|It isn.t available for this version of the game|off|standard|other_version;"'
check "the title and version in the log" 'grep -q "for this version of the game (no PSSR route for $ID 01.000.000)" "$T/share/KytyPS5-Native/logs/$ID.log"'
check "1080 to 4K" 'envv KYTY_FALLBACKS | grep -q "output|1080p|4K|It is not available for this game|off|2160|not_this_game$" && [ -z "$(envv KYTY_UPSCALE_OUTPUT)" ]'
check "notices named as the rows" 'grep -q "Upscaling mode: PS5$" "$T/emu-env" && grep -q "^Upscale to: 4K$" "$T/emu-env"'
rm -rf "$T"

echo "== output 1080 on a game that takes it: with FSR 3.1, and kept beside the game's own upscaler"
for up in fsr3 game; do
	setup $up 0 KYTY_UPSCALE_OUTPUT=1080
	run
	check "$up: 1080 passed on, nothing to tell" '[ "$(envv KYTY_UPSCALE_OUTPUT)" = 1080 ] && [ -z "$(envv KYTY_FALLBACKS)" ]'
	check "$up: the game is told of no other screen" '[ -z "$(envv KYTY_VIDEO_OUT_RESOLUTION)" ]'
	rm -rf "$T"
done

echo "== Dynamic preset with FSR 3.1 runs Quality, said (G47)"
setup fsr3 0 KYTY_UPSCALE_PRESET=dynamic
run
check "quality patch" 'patch_is quality'
check "no height for the menu: the profile has none" '[ -z "$(envv KYTY_MENU_GAME_LINES)" ]'
check "said" 'envv KYTY_FALLBACKS | grep -q "^render|the game.s size|1440p|FSR 3.1.6 (Kyty) needs one fixed size|off|fixed:1440|needs_fixed$"'
check "notice, in words for a size" 'grep -q "Render resolution: 1440p$" "$T/emu-env" && grep -q "Not the game.s size: needs Fixed$" "$T/emu-env"'
rm -rf "$T"

echo "== title-defaults game (unchanged)"
setup game 0
run
check "upscaler game" '[ "$(envv KYTY_UPSCALER)" = game ]'
check "no preset, no output, no patch" '[ -z "$(envv KYTY_UPSCALE_PRESET)$(envv KYTY_UPSCALE_OUTPUT)$(envv KYTY_RENDER_PRESET_PATCH)" ]'
rm -rf "$T"

echo "== menu file fsr3 over title-defaults game, with a preset of the player's"
setup game 0
printf 'KYTY_UPSCALER=fsr3\nKYTY_UPSCALE_PRESET=balanced\n' > "$C/menu/$ID"
run
check "upscaler fsr3" '[ "$(envv KYTY_UPSCALER)" = fsr3 ]'
check "player's preset patch" 'patch_is balanced'
check "title-defaults output" '[ "$(envv KYTY_UPSCALE_OUTPUT)" = 1440 ]'
rm -rf "$T"

echo "== the menu file's choice wins over the env file's line"
setup game 0
printf 'KYTY_UPSCALER=game\nKYTY_FLIP_RATE=1\n' >> "$C/env/$ID"
printf 'KYTY_UPSCALER=fsr3\n' > "$C/menu/$ID"
run
check "upscaler fsr3 (menu)" '[ "$(envv KYTY_UPSCALER)" = fsr3 ]'
check "flip rate 1 (env file, no menu line)" '[ "$(envv KYTY_FLIP_RATE)" = 1 ]'
check "no row greyed" '[ -z "$(envv KYTY_ENV_FILE_KEYS)" ]'
check "said in the log" 'grep -q "KYTY_UPSCALER=fsr3 from the menu file" "$T/share/KytyPS5-Native/logs/$ID.log"'
rm -rf "$T"

echo "== KYTYPS5_PIN keeps the env file's value, the row is greyed"
setup game 0
printf 'KYTY_UPSCALER=game\nKYTYPS5_PIN=KYTY_UPSCALER\n' >> "$C/env/$ID"
printf 'KYTY_UPSCALER=fsr3\nKYTY_FLIP_RATE=0\n' > "$C/menu/$ID"
run
check "upscaler game (pinned)" '[ "$(envv KYTY_UPSCALER)" = game ]'
check "flip rate 0 (menu, not pinned)" '[ "$(envv KYTY_FLIP_RATE)" = 0 ]'
check "greyed row named" '[ "$(envv KYTY_ENV_FILE_KEYS)" = KYTY_UPSCALER ]'
rm -rf "$T"

echo "== HDR, profile without an HDR composite: title-defaults fsr3 keeps the game's own TAA"
setup fsr3 1
run
check "HDR run" 'grep -q -- "--hdr" "$T/emu-env" 2> /dev/null || grep -q "no HDR composite" "$T/share/KytyPS5-Native/logs/$ID.log" 2> /dev/null'
check "upscaler game" '[ "$(envv KYTY_UPSCALER)" = game ]'
check "said" 'envv KYTY_FALLBACKS | grep -q "^upscaler|FSR 3.1.6 (Kyty)|Game|It works only without HDR in this game. HDR: Decky, Settings|off|game|only_sdr$"'
check "the cause in the log" 'grep -q "no HDR composite" "$T/share/KytyPS5-Native/logs/$ID.log"'
rm -rf "$T"

echo "== HDR on for this game and the screen not in HDR: said what to do"
setup game 0
mkdir -p "$C/hdr"; echo on > "$C/hdr/$ID"
run
check "said" '[ "$(envv KYTY_FALLBACKS)" = "hdr|HDR|SDR|The screen is not in HDR. Turn HDR on in Steam, Settings, Display|off|sdr|screen_not_hdr" ]'
rm -rf "$T"

echo "== HDR, the env file's fsr3 (the player's): kept"
setup game 1 KYTY_UPSCALER=fsr3
run
check "upscaler fsr3" '[ "$(envv KYTY_UPSCALER)" = fsr3 ]'
rm -rf "$T"

REPO=$(cd "$(dirname "$SRC")/../.." && pwd)
echo "== PPSA26344 (a mapped table), the game's own upscaler: no preset runs, none shown"
ID=PPSA26344
setup_table() { # <title-defaults upscaler> [env lines...]: with its shipped profile alone
	setup "$1" 0 "${@:2}"
	rm -f "$T/bin/title-profiles/"*.json
	cp "$REPO/beta/title-profiles/"PPSA26344-*.json "$T/bin/title-profiles/"
	printf '{"titleId": "%s", "contentVersion": "02.002.000"}\n' "$ID" > "$T/game/sce_sys/param.json"
}
setup_table game
run
check "profile picked" 'basename "$(envv KYTY_UPSCALER_PROFILE)" | grep -q "^PPSA26344-02.002.000-"'
check "the HLX set-up runs" '[ "$(envv KYTY_HLX_MISSING)" = missing:hlx_helper ]'
check "HLX output sizes offered" '[ "$(envv KYTY_MENU_OUTPUT_HLX)" = 1800,1440,1080 ]'
check "no preset" '[ -z "$(envv KYTY_UPSCALE_PRESET)" ]'
check "menu default: the game's own" '[ -z "$(envv KYTY_MENU_RENDER_DEFAULT)" ]'
rm -rf "$T"

echo "== PPSA26344, FSR 3.1 from the menu file: title-defaults' preset runs and is shown"
setup_table game
printf 'KYTY_UPSCALER=fsr3\n' > "$C/menu/$ID"
run
check "preset performance" '[ "$(envv KYTY_UPSCALE_PRESET)" = performance ]'
check "menu default performance" '[ "$(envv KYTY_MENU_RENDER_DEFAULT)" = performance ]'
rm -rf "$T"

echo "== PPSA26344, the game's own with the player's preset: shown"
setup_table game KYTY_UPSCALE_PRESET=balanced
run
check "menu default balanced" '[ "$(envv KYTY_MENU_RENDER_DEFAULT)" = balanced ]'
rm -rf "$T"

echo "== PPSA26344, its profile named by the env file: the table is known all the same"
setup_table game "KYTY_UPSCALER_PROFILE=$(ls "$REPO/beta/title-profiles/"PPSA26344-*-*.json)" KYTY_UPSCALE_PRESET=balanced
rm -f "$T/bin/title-profiles/"*.json
run
check "HLX output sizes offered" '[ "$(envv KYTY_MENU_OUTPUT_HLX)" = 1800,1440,1080 ]'
check "menu default balanced" '[ "$(envv KYTY_MENU_RENDER_DEFAULT)" = balanced ]'
rm -rf "$T"

echo "== the copy of the profile follows the shipped file, whatever the files' times say"
setup_table game
run
COPY=$(envv KYTY_UPSCALER_PROFILE)
check "copied" 'cmp -s "$COPY" "$T/bin/title-profiles/$(basename "$COPY")"'
run
check "the same file: nothing renewed" '[ ! -e "$COPY.old" ]'
sed -i 's/"schema_version": [0-9]*/"schema_version": 2/' "$COPY"
cp "$COPY" "$T/older"
touch -d "2001-01-01" "$T/bin/title-profiles/"*.json
run
check "an older one with a newer time: renewed" 'cmp -s "$COPY" "$T/bin/title-profiles/$(basename "$COPY")"'
check "and kept" 'cmp -s "$COPY.old" "$T/older"'
check "said" 'grep -q "was not the shipped profile: renewed" "$T/share/KytyPS5-Native/logs/$ID.log"'
rm -rf "$T"

echo "== the calibration beside it: another shipped one arrives, Kyty's own measurement stays"
setup_table game
cal_ship() { printf '{"schema": "kyty-taa-calibration", "of": "%s"}\n' "$1" > "$(ls "$T/bin/title-profiles/"PPSA26344-*-*.json | grep -v calibration | sed 's/json$/calibration.json/')"; }
cal_is() { grep -q "\"$1\"" "$CAL${2:-}" 2> /dev/null; } # <who wrote it> [.old]
cal_ship first
run
CAL=$(envv KYTY_UPSCALER_PROFILE | sed 's/json$/calibration.json/')
check "copied" 'cal_is first'
run
check "the same one: nothing renewed" 'cal_is first && [ ! -e "$CAL.old" ]'
cal_ship corrected
run
check "the shipped one corrected: renewed, the old one kept" 'cal_is corrected && cal_is first .old'
check "said" 'grep -q "was not from the shipped calibration: renewed" "$T/share/KytyPS5-Native/logs/$ID.log"'
echo '{"of": "measured"}' > "$CAL"
run
check "Kyty's own measurement stays" 'cal_is measured && cal_is first .old'
rm -f "$CAL.shipped"
run
check "one that nobody noted: renewed once, kept" 'cal_is corrected && cal_is measured .old'
rm -f "$T/bin/title-profiles/"*.calibration.json
run
check "no longer shipped: Kyty measures" '[ ! -e "$CAL" ] && [ ! -e "$CAL.shipped" ] && cal_is corrected .old'
echo '{"of": "measured"}' > "$CAL"
run
check "none shipped: the measurement stays" 'cal_is measured'
rm -rf "$T"

echo "== PPSA26344, another version: no profile, nothing offered"
setup_table game
printf '{"titleId": "%s", "contentVersion": "02.003.000"}\n' "$ID" > "$T/game/sce_sys/param.json"
run
check "no profile" '[ -z "$(envv KYTY_UPSCALER_PROFILE)$(envv KYTY_MENU_OUTPUT_HLX)$(envv KYTY_HLX_MISSING)" ]'
rm -rf "$T"
ID=TEST00001

echo "== PPSA38500 test copy, FSR 3.1: the Render resolution line picks the preset (G39)"
ID=PPSA38500 LINES_OF_GAME=1440
rr_case() { # <name> <expected preset> <env lines...>: title-defaults fsr3 (preset performance)
	local name=$1 want=$2
	shift 2
	setup fsr3 0 "$@"
	[ -n "${MENU:-}" ] && printf '%b' "$MENU" > "$C/menu/$ID"
	run
	check "$name: preset $want" '[ "$(envv KYTY_UPSCALE_PRESET)" = '"$want"' ] && patch_is '"$want"
	rm -rf "$T"
}
rr_case "game (env)" quality KYTY_RENDER_RESOLUTION=game
MENU='KYTY_RENDER_RESOLUTION=fixed:1300\n' rr_case "fixed:1300 (menu)" balanced
MENU='KYTY_RENDER_RESOLUTION=scale:75\n' rr_case "scale:75" performance
MENU='KYTY_RENDER_RESOLUTION=scale:50\n' rr_case "scale:50" ultra_performance
MENU='KYTY_RENDER_RESOLUTION=fixed:600\n' rr_case "fixed:600 (none below: the smallest)" ultra_performance
MENU='KYTY_RENDER_RESOLUTION=fixed:2160\nKYTY_UPSCALE_PRESET=performance\n' rr_case "menu preset gives way" dlaa
MENU='KYTY_RENDER_RESOLUTION=game,min:720\n' rr_case "game with a floor" quality
rr_case "env preset wins" balanced KYTY_RENDER_RESOLUTION=game KYTY_UPSCALE_PRESET=balanced
rr_case "no line: title-defaults" performance
setup game 0 KYTY_RENDER_RESOLUTION=game
run
check "the game's own height for the menu" '[ "$(envv KYTY_MENU_GAME_LINES)" = 1440 ]'
check "game's own upscaler: no preset patch" '[ -z "$(envv KYTY_RENDER_PRESET_PATCH)" ]'
rm -rf "$T"
setup fsr3 0 KYTY_RENDER_RESOLUTION=game
run
check "player's preset flag" '[ "$(envv KYTY_RENDER_PRESET_PLAYER)" = 1 ]'
check "logged" 'grep -q "render preset quality from the Render resolution choice game" "$T/out" "$T/share/KytyPS5-Native/logs/$ID.log" 2> /dev/null'
rm -rf "$T"
ID=TEST00001 LINES_OF_GAME=

echo "== PPSA38500's PSSR route: title-defaults' output for the route (upscale_output_pssr); the player's line wins"
ID=PPSA38500
pssr_out_case() { # <name> <expected KYTY_UPSCALE_OUTPUT> <menu file>
	setup fsr3 0
	printf '{"titleId": "%s", "contentVersion": "01.002.001"}\n' "$ID" > "$T/game/sce_sys/param.json"
	printf '{"upscaler": "fsr3", "upscale_output_pssr": "2560x1440"}\n' > "$T/bin/title-defaults/$ID.json"
	cp "$PROFILES/$ID-"*.pssr.json "$T/bin/title-profiles/"
	printf '%b' "$3" > "$C/menu/$ID"
	run
	check "$1" '[ "$(envv KYTY_UPSCALE_OUTPUT)" = "'"$2"'" ]'
	rm -rf "$T"
}
pssr_out_case "PSSR route, no line: 1440" 1440 'KYTY_IMAGE_SOURCE=pssr\n'
pssr_out_case "PSSR route, the player's 4K line stays" 2160 'KYTY_IMAGE_SOURCE=pssr\nKYTY_UPSCALE_OUTPUT=2160\n'
pssr_out_case "PSSR route, the player's 1800 line stays" 1800 'KYTY_IMAGE_SOURCE=pssr\nKYTY_UPSCALE_OUTPUT=1800\n'
pssr_out_case "PSSR route, the player's 1080 line stays" 1080 'KYTY_IMAGE_SOURCE=pssr\nKYTY_UPSCALE_OUTPUT=1080\n'
pssr_out_case "Standard route: no output set" "" 'KYTY_IMAGE_SOURCE=standard\n'
ID=TEST00001

echo "== a profile not checked on this title ID (game.untested_title_ids): the menu marks it; others unmarked"
setup fsr3 0
run
check "checked profile: no mark" '[ -z "$(envv KYTY_MENU_PROFILE_UNTESTED)" ]'
sed -i 's/"version": "01.000.000"}/"version": "01.000.000", "title_ids": ["TEST00009", "'"$ID"'"], "untested_title_ids": ["'"$ID"'"]}/' "$T/bin/title-profiles/$ID-01.000.000.json"
run
check "untested ID: marked" '[ "$(envv KYTY_MENU_PROFILE_UNTESTED)" = 1 ]'
sed -i 's/"untested_title_ids": \["'"$ID"'"\]/"untested_title_ids": ["TEST00009"]/' "$T/bin/title-profiles/$ID-01.000.000.json"
run
check "another ID untested: not marked" '[ -z "$(envv KYTY_MENU_PROFILE_UNTESTED)" ]'
rm -rf "$T"

echo "== Demon's Souls EU (PPSA01342) with the shipped files: the PPSA01341 profile, marked, the route's hang fixes"
if [ -f "$REPO/beta/title-defaults/PPSA01342.json" ]; then
	ID=PPSA01342
	setup game 0
	rm -f "$T/bin/title-profiles/"*.json
	cp "$REPO/beta/title-profiles/PPSA01341-01.007.000-"*.json "$T/bin/title-profiles/"
	cp "$REPO/beta/title-defaults/PPSA01342.json" "$T/bin/title-defaults/"
	printf '{"titleId": "%s", "contentVersion": "01.007.000"}\n' "$ID" > "$T/game/sce_sys/param.json"
	run
	check "profile picked" 'basename "$(envv KYTY_UPSCALER_PROFILE)" | grep -q "^PPSA01341-01.007.000-"'
	check "marked untested" '[ "$(envv KYTY_MENU_PROFILE_UNTESTED)" = 1 ]'
	check "the emulator's own default frees the images" '[ -z "$(envv KYTY_HLX_DEFER_FREE)" ]'
	check "and sizes them" '[ -z "$(envv KYTY_UPSCALER_FIT)" ]'
	check "composite route on" '[ "$(envv KYTY_UPSCALER_RR_COMPOSITE)" = 1 ]'
	check "its outputs offered" '[ "$(envv KYTY_MENU_OUTPUT_HLX)" = 1800,1440,1080 ]'
	printf 'KYTY_UPSCALER_RR_COMPOSITE=0\n' > "$C/env/$ID"
	run
	check "without the route: not offered" '[ -z "$(envv KYTY_MENU_OUTPUT_HLX)" ]'
	rm -rf "$T"
	ID=TEST00001
fi

echo "== ASTRO BOT EU (PPSA21567) with the shipped files: David's EU profile, marked, presets offered; a patch only for an executable that has its bytes"
if [ -f "$REPO/beta/title-defaults/PPSA21567.json" ]; then
	ID=PPSA21567
	setup game 0
	rm -f "$T/bin/title-profiles/"*.json
	cp "$REPO/beta/title-profiles/PPSA21567-"*.json "$T/bin/title-profiles/"
	cp "$REPO/beta/title-defaults/PPSA21567.json" "$T/bin/title-defaults/"
	printf '{"titleId": "%s", "contentVersion": "01.018.000"}\n' "$ID" > "$T/game/sce_sys/param.json"
	printf 'KYTY_UPSCALER=fsr3\n' > "$C/menu/$ID"
	run
	check "profile picked" 'basename "$(envv KYTY_UPSCALER_PROFILE)" | grep -q "^PPSA21567-01.018.000-"'
	check "marked untested" '[ "$(envv KYTY_MENU_PROFILE_UNTESTED)" = 1 ]'
	check "title-defaults preset" '[ "$(envv KYTY_UPSCALE_PRESET)" = performance ]'
	check "patch left out: its original bytes are not in this executable" '[ -z "$(envv KYTY_RENDER_PRESET_PATCH)" ]'
	check "said" 'envv KYTY_FALLBACKS | grep -q "render|1080p|the game.s size|This version of the game renders at its own size only|off|game|own_size_only"'
	check "notice, what runs in words" 'grep -q "Render resolution: The game.s size$" "$T/emu-env" && grep -q "Not 1080p: only its own size$" "$T/emu-env"'
	check "the patch in the log" 'grep -q "its own size only (.*\.json does not match this executable)" "$T/share/KytyPS5-Native/logs/$ID.log"'
	check "every preset offered" '[ "$(envv KYTY_MENU_RENDER_PRESETS)" = dlaa,ultra_quality,quality,balanced,performance,ultra_performance ]'
	rm -rf "$T"
	ID=TEST00001
fi

echo "== Silksong (PPSA12544) with the shipped title-defaults: the player's output 1080 tells the game 1080 (no profile)"
if [ -f "$REPO/beta/title-defaults/PPSA12544.json" ]; then
	ID=PPSA12544
	setup game 0
	rm -f "$T/bin/title-profiles/"*.json
	cp "$REPO/beta/title-defaults/PPSA12544.json" "$T/bin/title-defaults/"
	run
	check "no line: 4K" '[ -z "$(envv KYTY_VIDEO_OUT_RESOLUTION)" ]'
	check "1080 offered" '[ "$(envv KYTY_MENU_OUTPUT_GAME)" = 1080 ]'
	printf 'KYTY_UPSCALE_OUTPUT=1080\n' > "$C/menu/$ID"
	run
	check "player's 1080: told 1080" '[ "$(envv KYTY_VIDEO_OUT_RESOLUTION)" = 1080 ]'
	rm -rf "$T"
	ID=TEST00001
fi

echo "== PPSA38500 and a region: a Kyty upscaler's 1080p output (#73)"
if [ -f "$REPO/beta/title-profiles/ppsa38500-render-preset.py" ]; then
	for ID in PPSA38500 PPSA01547; do
		setup_1080() { # menu lines
			setup fsr3 0
			rm -f "$T/bin/title-profiles/"*.json
			cp "$REPO/beta/title-profiles/"PPSA38500-01.003.001-* "$REPO/beta/title-profiles/ppsa38500-render-preset.py" "$T/bin/title-profiles/"
			printf '{"titleId": "%s", "contentVersion": "01.003.001"}\n' "$ID" > "$T/game/sce_sys/param.json"
			python3 -I - "$T" <<- 'EOF'
				import glob, json, sys
				t = sys.argv[1]
				off = {m["off"] for p in glob.glob(t + "/bin/title-profiles/*-render-*.json") for mod in json.load(open(p))["mods"] for m in mod["memory"]}
				open(t + "/game/eboot.bin", "wb").write(b"EBOOT" + b"".join(bytes.fromhex(o) for o in sorted(off)))
			EOF
			printf "$1" > "$C/menu/$ID"
			run
		}
		shipped() { basename "$(envv KYTY_RENDER_PRESET_PATCH)" | sed 's/.*-render-//; s/\.json$//'; }
		setup_1080 'KYTY_UPSCALE_OUTPUT=1080\n'
		check "$ID 1080 offered" '[ "$(envv KYTY_MENU_OUTPUT_HLX)" = 1800,1440,1080 ]'
		check "$ID default: title-defaults' plan as shipped (1920x1080)" '[ "$(envv KYTY_UPSCALE_OUTPUT) $(shipped)" = "1080 performance" ] && [ -z "$(envv KYTY_RENDER_PRESET_SCALED)" ]'
		check "$ID no fallback" '[ -z "$(envv KYTY_FALLBACKS)" ]'
		rm -rf "$T"
		setup_1080 'KYTY_UPSCALE_OUTPUT=1080\nKYTY_RENDER_RESOLUTION=fixed:720\n'
		check "$ID Render resolution 720: the shipped 1280x720 plan" '[ "$(envv KYTY_UPSCALE_OUTPUT) $(shipped)" = "1080 ultra_performance" ] && [ -z "$(envv KYTY_FALLBACKS)" ]'
		rm -rf "$T"
		setup_1080 'KYTY_UPSCALE_OUTPUT=2160\n'
		check "$ID 4K unchanged: the shipped performance plan" '[ "$(basename "$(envv KYTY_RENDER_PRESET_PATCH)")" = PPSA38500-01.003.001-render-performance.json ] && [ -z "$(envv KYTY_RENDER_PRESET_SCALED)" ]'
		rm -rf "$T"
	done
	ID=TEST00001
fi

echo "== PPSA10112 with its shipped profile: the engine takes the upscale target, unless its switch is off"
if ls "$REPO/beta/title-profiles/"PPSA10112-*.json > /dev/null 2>&1; then
	ID=PPSA10112
	setup_eng() { # env lines...
		setup fsr3 0 "$@"
		rm -f "$T/bin/title-profiles/"*.json
		cp "$REPO/beta/title-profiles/"PPSA10112-*.json "$T/bin/title-profiles/"
		printf '{"titleId": "%s", "contentVersion": "01.000.001"}\n' "$ID" > "$T/game/sce_sys/param.json"
		printf 'KYTY_UPSCALE_OUTPUT=1440\n' > "$C/menu/$ID"
		run
	}
	setup_eng
	check "outputs offered" '[ "$(envv KYTY_MENU_OUTPUT_HLX)" = 1800,1440,1080 ]'
	check "the player's 1440 passed on" '[ "$(envv KYTY_UPSCALE_OUTPUT)" = 1440 ] && [ -z "$(envv KYTY_FALLBACKS)" ]'
	rm -rf "$T"
	for sw in KYTY_RENDER_DRS_UPSAMPLING KYTY_RENDER_DRS_BOUNDS; do
		setup_eng "$sw=0"
		check "$sw=0: not offered" '[ -z "$(envv KYTY_MENU_OUTPUT_HLX)" ]'
		check "$sw=0: 4K, and said so" '[ -z "$(envv KYTY_UPSCALE_OUTPUT)" ] && [[ "$(envv KYTY_FALLBACKS)" = "output|1440p|4K|A flag switches it off: Decky, Flags|off|2160|flag_off" ]]'
		rm -rf "$T"
	done
	ID=TEST00001
fi

echo "== a choice that another one is in the way of: kept in the menu file, and the start is as without it (I109)"
kept_case() { # <name> <title id> <version> <menu file without it> <lines that are kept> <name whose value may differ>...
	local name=$1 lines=$4 kept=$5 differ
	ID=$2
	setup game 0
	rm -f "$T/bin/title-profiles/"*.json "$T/bin/title-defaults/$ID.json"
	cp "$REPO/beta/title-profiles/$ID-"* "$T/bin/title-profiles/" 2> /dev/null
	cp "$REPO/beta/title-defaults/$ID.json" "$T/bin/title-defaults/" 2> /dev/null
	printf '{"titleId": "%s", "contentVersion": "%s"}\n' "$ID" "$3" > "$T/game/sce_sys/param.json"
	differ=$(printf '%s|' "${@:6}")
	printf '%b' "$lines" > "$C/menu/$ID"
	run
	grep -vE "^(${differ}_)=" "$T/emu-env" | sort > "$T/without"
	printf '%b' "$lines$kept" > "$C/menu/$ID"
	run
	grep -vE "^(${differ}_)=" "$T/emu-env" | sort > "$T/with"
	check "$name: the same start" 'grep -q "^KYTY_FALLBACKS=" "$T/with" && ! grep -qE "^KYTY_FALLBACKS=.*(upscaler|output|source|framegen)[|]" "$T/with" && diff "$T/without" "$T/with"'
	check "$name: the file is as it was" '[ "$(cat "$C/menu/$ID")" = "$(printf "%b" "'"$lines$kept"'")" ]'
}
if ls "$REPO/beta/title-profiles/"*.pssr.json > /dev/null 2>&1; then
	for t in "PPSA26344 02.002.000" "PPSA01341 01.007.000" "PPSA01317 01.710.000" "PPSA38500 01.002.001" "PPSA10112 01.000.001" "PPSA07631 01.005.002"; do
		kept_case "${t% *} 1440p, the game's own upscaler" $t 'KYTY_UPSCALER=game\n' 'KYTY_UPSCALE_OUTPUT=1440\n' KYTY_UPSCALE_OUTPUT
		check "${t% *}: passed on for the menu, no other screen, no plan" \
			'[ "$(envv KYTY_UPSCALE_OUTPUT)" = 1440 ] && [ -z "$(envv KYTY_VIDEO_OUT_RESOLUTION)$(envv KYTY_RENDER_PRESET_PATCH)$(envv KYTY_UPSCALE_PRESET)" ]'
		rm -rf "$T"
	done
	for t in "PPSA38500 01.002.001" "PPSA07631 01.005.002" "PPSA01341 01.007.000" "PPSA21564 01.019.000" "PPSA03671 01.001.005" "PPSA26344 02.002.000" "PPSA01317 01.710.000"; do
		kept_case "${t% *} PSSR, the game's own upscaler" $t 'KYTY_UPSCALER=game\n' 'KYTY_IMAGE_SOURCE=pssr\n' KYTY_IMAGE_SOURCE
		check "${t% *}: the route is not asked for" '[ -z "$(envv KYTY_PSSR_BASE)" ]'
		printf 'KYTY_UPSCALER=fsr3\nKYTY_IMAGE_SOURCE=pssr\n' > "$C/menu/$ID"
		run
		check "${t% *}: with one of Kyty's it is" '[ "$(envv KYTY_PSSR_BASE)" = 1 ]'
		rm -rf "$T"
	done
	P=KYTY_MAKO_FG_VARIANT=program
	kept_case "the program, the dynamic cadence" PPSA38500 01.002.001 'KYTY_UPSCALER=fsr3\nKYTY_FRAMEGEN=mako_dynamic\n' "$P"'\n' KYTY_MAKO_FG_VARIANT
	check "Kyty's runtime" '[ "$(envv KYTY_MAKO_FG_VARIANT)" = flow ]'
	rm -rf "$T"
	kept_case "the program, PSSR" PPSA38500 01.002.001 'KYTY_UPSCALER=fsr3\nKYTY_IMAGE_SOURCE=pssr\nKYTY_FRAMEGEN=mako\n' "$P"'\n' KYTY_MAKO_FG_VARIANT
	check "PSSR, and Kyty's runtime" '[ "$(envv KYTY_PSSR_BASE)" = 1 ] && [ "$(envv KYTY_MAKO_FG_VARIANT)" = flow ]'
	printf 'KYTY_UPSCALER=game\nKYTY_IMAGE_SOURCE=pssr\nKYTY_FRAMEGEN=mako\n%s\n' "$P" > "$C/menu/$ID"
	run
	check "with the game's own upscaler the program is back" '[ -z "$(envv KYTY_PSSR_BASE)" ] && [ "$(envv KYTY_MAKO_FG_VARIANT)" = program ]'
	rm -rf "$T"
	kept_case "no profile: the program, one of Kyty's upscalers" PPSA07631 01.005.002 "KYTY_UPSCALER=fsr3\nKYTY_FRAMEGEN=off\n$P\n" 'KYTY_FRAMEGEN=mako\n'
	check "no frame generation" '[ "$(envv KYTY_PSSR_BASE)" = 1 ] && [ "$(envv KYTY_FRAMEGEN)" = off ]'
	rm -rf "$T"
	echo "== the PSSR route picks an upscaler where the player has chosen none, or one that cannot run (KYTY_QSSR)"
	route() { # <title id> <version> <menu file> [env lines...]
		ID=$1
		setup game 0 "${@:4}"
		rm -f "$T/bin/title-profiles/"*.json "$T/bin/title-defaults/$ID.json"
		cp "$REPO/beta/title-profiles/$ID-"* "$T/bin/title-profiles/" 2> /dev/null
		cp "$REPO/beta/title-defaults/$ID.json" "$T/bin/title-defaults/" 2> /dev/null
		printf '{"titleId": "%s", "contentVersion": "%s"}\n' "$ID" "$2" > "$T/game/sce_sys/param.json"
		printf '%b' "$3" > "$C/menu/$ID"
		run
	}
	quiet() { ! envv KYTY_FALLBACKS | grep -qE "(^|;)(upscaler|source)[|]"; }
	for t in "PPSA38500 01.002.001" "PPSA07631 01.005.002" "PPSA01341 01.007.000" "PPSA21564 01.019.000" "PPSA03671 01.001.005" "PPSA26344 02.002.000" "PPSA01317 01.710.000"; do
		route $t 'KYTY_IMAGE_SOURCE=pssr\n' KYTY_QSSR=1
		check "${t% *}: none chosen: the route is open, and nobody has written one" '[ "$(envv KYTY_PSSR_BASE)" = 1 ] && [ -z "$(envv KYTY_UPSCALER)" ] && quiet'
		check "${t% *}: nor in the menu file" '[ "$(cat "$C/menu/$ID")" = KYTY_IMAGE_SOURCE=pssr ]'
		printf 'KYTY_QSSR_PICK=0\n' >> "$C/env/$ID"
		run
		check "${t% *}: switched off by itself: as before" '[ -z "$(envv KYTY_PSSR_BASE)" ]'
		rm -rf "$T"
		route $t 'KYTY_IMAGE_SOURCE=pssr\n' KYTY_QSSR=0
		check "${t% *}: without QSSR: as before" '[ -z "$(envv KYTY_PSSR_BASE)" ]'
		printf 'KYTY_QSSR=1 # for every game\n' > "$C/env-default"
		: > "$C/env/$ID"
		run
		check "${t% *}: switched on for every game" '[ "$(envv KYTY_PSSR_BASE)" = 1 ] && [ "$(envv KYTY_QSSR)" = 1 ]'
		for v in 10:1 1x:1 0x: 00:; do # (as Kyty reads it: the first character, of the first line that has one)
			printf 'KYTY_QSSR=\nKYTY_QSSR=%s\nKYTY_QSSR=0\n' "${v%:*}" > "$C/env-default"
			run
			check "${t% *}: KYTY_QSSR=${v%:*}" '[ "$(envv KYTY_PSSR_BASE)" = "${v#*:}" ] && [ "$(envv KYTY_QSSR)" = "${v%:*}" ]'
		done
		rm -rf "$T"
		route $t 'KYTY_UPSCALER=game\nKYTY_IMAGE_SOURCE=pssr\n' KYTY_QSSR=1
		check "${t% *}: \"Game\" in the file is a choice: closed" '[ -z "$(envv KYTY_PSSR_BASE)" ] && [ "$(envv KYTY_UPSCALER)" = game ]'
		printf 'KYTY_UPSCALER=fsr3\nKYTY_IMAGE_SOURCE=pssr\n' > "$C/menu/$ID"
		run
		check "${t% *}: his own choice" '[ "$(envv KYTY_PSSR_BASE)" = 1 ] && [ "$(envv KYTY_UPSCALER)" = fsr3 ]'
		printf 'KYTY_UPSCALER=hlx_fsr4\nKYTY_IMAGE_SOURCE=pssr\n' > "$C/menu/$ID"
		run
		check "${t% *}: HLX is not set up: Kyty is told of the choice, and why" '[ "$(envv KYTY_PSSR_BASE)" = 1 ] && [ "$(envv KYTY_UPSCALER)" = hlx_fsr4 ] && [ "$(envv KYTY_HLX_MISSING)" = missing:hlx_helper ] && quiet'
		printf 'KYTY_IMAGE_SOURCE=standard\n' > "$C/menu/$ID"
		run
		check "${t% *}: without PS5 Pro nothing is picked" '[ -z "$(envv KYTY_PSSR_BASE)" ]'
		rm -rf "$T"
	done
	route PPSA01341 01.007.000 'KYTY_UPSCALER=fsr3\nKYTY_IMAGE_SOURCE=pssr\n'
	check "PPSA01341: its PSSR makes 4K, and so does the route" '[ "$(envv KYTY_UPSCALE_OUTPUT)" = 2160 ]'
	printf 'KYTY_UPSCALER=fsr3\n' > "$C/menu/$ID"
	run
	check "PPSA01341: at its TAA the output is as before" '[ "$(envv KYTY_UPSCALE_OUTPUT)" = 1440 ] && [ -z "$(envv KYTY_PSSR_BASE)" ]'
	rm -rf "$T"
	echo "== the settings of tests/upscaler-start.txt: what is handed over (what Kyty makes of it: picture_run_tests, UpscalerAtTheStart)"
	lines() { [ "$1" = - ] || printf '%s\n' "${1//,/$'\n'}"; }
	while read -r title env menu _ base upscaler sized _; do
		case $title in \#* | '') continue ;; esac
		version=01.002.001
		[ "$title" = PPSA07631 ] && version=01.005.002
		menu_text=$(lines "$menu")
		route "$title" "$version" "${menu_text//$'\n'/\\n}\n" "$(lines "$env")" < /dev/null
		[ "$sized" = '?' ] || { [ -n "$(envv KYTY_UPSCALE_PRESET)" ] && sized_now=yes || sized_now=no; [ "$sized" = "$sized_now" ] || sized="$sized, and it is $sized_now"; }
		given=$(envv KYTY_PSSR_BASE) chosen=$(envv KYTY_UPSCALER)
		check "$title $env $menu: ${given:--} ${chosen:--} $sized" '[ "${given:--} ${chosen:--}" = "$base $upscaler" ] && [ "${sized#*,}" = "$sized" ]'
		rm -rf "$T"
	done < "$REPO/tests/upscaler-start.txt"
	# QSSR is chosen and a switch holds it back: a start for the game's own upscaler, which is what Kyty runs then; the choice is passed on, for Kyty says why.
	for t in "PPSA38500 01.002.001" "PPSA07631 01.005.002"; do
		for off in KYTY_QSSR=0 KYTY_QSSR_STORE=0 "KYTY_QSSR_PSSR=0 KYTY_QSSR_TAA=0"; do
			for source in '' 'KYTY_IMAGE_SOURCE=pssr\n'; do
				[[ $t$source = PPSA38500* ]] || [ -n "$source" ] || continue # (without PS5 Pro nothing of Kyty's runs there)
				route $t "KYTY_UPSCALER=qssr\n$source" KYTY_QSSR=1 KYTY_QSSR_PICK=0 $off
				check "${t% *}: $off, ${source:+PS5 Pro, }a start for the game's own" '[ -z "$(envv KYTY_PSSR_BASE)$(envv KYTY_RENDER_PRESET_PATCH)$(envv KYTY_UPSCALE_PRESET)" ] && [ "$(envv KYTY_UPSCALER)" = qssr ] && quiet'
				rm -rf "$T"
			done
		done
	done
	route PPSA38500 01.002.001 'KYTY_UPSCALER=qssr\n' KYTY_QSSR=1 KYTY_QSSR_TAA=0
	check "KYTY_QSSR_TAA=0 beside the game's TAA: the same" '[ -z "$(envv KYTY_RENDER_PRESET_PATCH)" ] && [ "$(envv KYTY_UPSCALER)" = qssr ]'
	printf 'KYTY_UPSCALER=qssr\nKYTY_IMAGE_SOURCE=pssr\n' > "$C/menu/$ID"
	printf 'KYTY_QSSR=1\nKYTY_QSSR_STORE=0\n' > "$C/env/$ID"
	run
	check "where Kyty picks another for it: a start for that one" '[ "$(envv KYTY_PSSR_BASE)" = 1 ] && [ "$(envv KYTY_UPSCALE_PRESET)$(envv KYTY_UPSCALE_OUTPUT)" = performance1440 ] && [ "$(envv KYTY_UPSCALER)" = qssr ]'
	rm -rf "$T"
	route PPSA38500 01.002.001 'KYTY_IMAGE_SOURCE=pssr\n' KYTY_QSSR=1
	sizes() { envv KYTY_UPSCALE_PRESET; envv KYTY_UPSCALE_OUTPUT; envv KYTY_RENDER_PRESET_PATCH; }
	none=$(sizes)
	printf 'KYTY_UPSCALER=fsr3\nKYTY_IMAGE_SOURCE=pssr\n' > "$C/menu/$ID"
	run
	check "the title's preset and output, as with a chosen one" '[ "$none" = "$(sizes)" ] && [ "$(envv KYTY_UPSCALE_OUTPUT)" = 1440 ]'
	printf 'KYTY_IMAGE_SOURCE=pssr\nKYTY_QSSR_AGAIN=2026-01-02T03:04:05Z\n' > "$C/menu/$ID"
	run
	check "the plugin's Try again gets to Kyty" '[ "$(envv KYTY_QSSR_AGAIN)" = 2026-01-02T03:04:05Z ]'
	rm -rf "$T"
	ID=TEST00001
fi
echo "== 1080p that only the game's own upscaler makes, with one of Kyty's: the menu's line without a word, the env file's as before"
setup fsr3 0
sed -i 's/"upscale_composite": {[^}]*}/"none": {}/' "$T/bin/title-profiles/$ID-01.000.000.json"
printf '{"upscaler": "fsr3", "resolution": {"output_game": [2160, 1080]}}\n' > "$T/bin/title-defaults/$ID.json"
printf 'KYTY_UPSCALE_OUTPUT=1080\n' > "$C/menu/$ID"
run
check "kept, 4K" '[ -z "$(envv KYTY_UPSCALE_OUTPUT)$(envv KYTY_VIDEO_OUT_RESOLUTION)$(envv KYTY_FALLBACKS)" ]'
mv "$C/menu/$ID" "$C/env/$ID"
run
check "the env file's: said" 'envv KYTY_FALLBACKS | grep -q "^output|1080p|4K|It works only with Upscaler: Game|off|2160|needs_game$"'
rm -rf "$T"

echo "fails: $FAILS"
[ "$FAILS" = 0 ]

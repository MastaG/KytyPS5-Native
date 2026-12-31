#!/usr/bin/env python3
"""Writes everything that is made from beta/image-options.json (the image pipeline's catalog: rows, options, labels, texts,
measured costs; image-pipeline-design.md section 5, "One catalog"):
  src/graphics/picture/control/imageOptionsCatalog.h   compiled into Kyty
  src/graphics/picture/control/fallbackReasons.h       the same: why a choice does not run as asked, one enumerator a reason
  decky-plugin/src/imageOptions.json                   the Decky plugin's copy
  tools/kytyps5-native/kytyps5-run.sh                  the upscalers' labels, the outputs and its fallbacks' reasons, between two marks (BEGIN, END)
  decky-plugin/main.py                                 the rows' keys and their values, likewise
  decky-plugin/src/flagcatalog.ts                      the switches ("switches", "switch_rows") as rows of the flag manager, likewise

Usage: gen_image_options.py [repository root]      (default: two levels above this script)
       gen_image_options.py --check [root]          (exit 1 when one of them differs)

They are checked in, so the script and the plugin need no catalog beside them where they run. image_pipeline_tests compares
the header with the JSON, the plugin's tests run --check. A catalog that leaves something out is not written (faults)."""
import json
import os
import re
import sys

HEADER = "src/graphics/picture/control/imageOptionsCatalog.h"
REASONS = "src/graphics/picture/control/fallbackReasons.h"
SOURCE = "beta/image-options.json"
DECKY = "decky-plugin/src/imageOptions.json"  # the Decky plugin's copy (rollup bundles files under its src only)
RUN_SCRIPT = "tools/kytyps5-native/kytyps5-run.sh"
PLUGIN = "decky-plugin/main.py"
FLAGS = "decky-plugin/src/flagcatalog.ts"
BEGIN = "# BEGIN image-options: written by tools/image-options/gen_image_options.py from beta/image-options.json\n"
END = "# END image-options\n"
IN_TS = "          // "  # (what the two lines begin with there, for "# ")


def cstr(s):
    if s is None:
        return "nullptr"
    out = []
    for ch in str(s):
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif ch == "\n":
            out.append("\\n")
        else:
            out.append(ch)
    return '"' + "".join(out) + '"'


def ident(key):
    return "".join(c if c.isalnum() else "_" for c in key)


def num(v, none):
    return none if v is None else repr(v) if isinstance(v, float) else str(int(v))


MOST_SHORT = 18  # characters of a short reason: beside a row's value there is room for 26 today, and a translation is longer
SIZES = {(r, o) for o in (1080, 1440, 2160) for r in (1080, 1440, 2160) if r <= o}  # (control/optionCosts.cpp, Bucket)


def faults(cat):
    """What an entry leaves out: a text, the reason of its missing files, an upscaler's memory at a size."""
    out = []
    rows = {r["key"]: r["options"] for r in cat["rows"]}
    reasons = {x["code"] for x in cat["reasons"] if x["text"]}
    for key, options in rows.items():
        for name in ("key", "value"):
            names = [o[name] for o in options]
            out += ["%s: %s %r twice" % (key, name, n) for n in sorted(set(names)) if names.count(n) > 1]
        for o in options:
            if not o["label"]:
                out.append("%s=%s: no label" % (key, o["value"]))
            if key in ("upscaler", "framegen") and not o.get("description"):
                out.append("%s=%s: no description" % (key, o["value"]))
            if "switch" in o and (o["switch"] not in cat["switches"] or o["switch"] not in cat["switch_rows"]):
                out.append("%s=%s: %s is no switch" % (key, o["value"], o["switch"]))
            if o.get("missing", "") and o["missing"] not in reasons:
                out.append("%s=%s: %s is no reason" % (key, o["value"], o["missing"]))
    upscalers = {o["value"] for o in rows["upscaler"][1:]}  # (the first is the game's own)
    measured = {}
    for m in cat["memory"]["upscaler"]:
        measured.setdefault(m["option"], []).append((m["render"], m["output"]))
    counts_as = {x["option"]: x["as"] for x in cat["memory"]["upscaler_as"]}
    out += ["memory of %s: no such upscaler" % u for u in sorted((set(measured) | set(counts_as)) - upscalers)]
    for u in sorted(upscalers):
        sizes = measured.get(u, []) if u not in counts_as else measured.get(counts_as[u], [])
        if u in counts_as and u in measured:
            out.append("memory of %s: measured, and counted as %s" % (u, counts_as[u]))
        if sorted(sizes) != sorted(SIZES):
            out.append("memory of %s: not one figure for each of %s" % (u, sorted(SIZES)))
    codes = [x["code"] for x in cat["fallback_reasons"]]
    out += ["fallback_reasons: %s twice" % c for c in sorted(set(codes)) if codes.count(c) > 1]
    out += ["fallback_reasons: %r is no code" % c for c in codes if not re.fullmatch("[a-z][a-z0-9]*(_[a-z0-9]+)*", c)]
    for x in cat["fallback_reasons"]:
        out += ["fallback_reasons: %s has no %s" % (x["code"], k) for k in ("text", "short") if not x.get(k)]
        if len(x.get("short", "").replace("{x}", "120")) > MOST_SHORT:
            out.append("fallback_reasons: %s: %r is longer than %d" % (x["code"], x["short"], MOST_SHORT))
    for c in cat["costs"]:
        if c["option"] not in [o["value"] for o in rows.get(c["row"], [])]:
            out.append("costs: no option %s=%s" % (c["row"], c["option"]))
    return out


def generate(cat):
    L = []
    w = L.append
    w("// Generated by tools/image-options/gen_image_options.py from beta/image-options.json: do not edit by hand.")
    w("// The image pipeline's catalog (image-pipeline-design.md section 5): rows, options, labels, texts, measured costs.")
    w("// tests/ImagePipelineTests.cpp checks it against the JSON.")
    w("#pragma once")
    w("")
    w("namespace Picture::Control::Catalog {")
    w("")
    w("struct Group {")
    w("\tconst char* key;")
    w("\tconst char* label;")
    w("};")
    w("struct Option {")
    w("\tconst char* key;   // the design's option key")
    w("\tconst char* value; // the menu-file value")
    w("\tconst char* label;")
    w("\tconst char* description;")
    w("\tconst char* missing; // the reason when its own files are not on this PC; \"\": it has none of its own")
    w("\tconst char* keeps_speed = \"\"; // the description for a game that keeps its speed at any frame rate; \"\": the same one")
    w("};")
    w("struct Row {")
    w("\tconst char*   key;")
    w("\tconst char*   label;")
    w("\tconst char*   alt_label; // nullptr: none")
    w("\tconst char*   group;")
    w("\tconst char*   menu_key;")
    w("\tconst char*   description;")
    w("\tconst Option* options; // nullptr: the options are steps the title offers (render_value, lowest)")
    w("\tint           option_count;")
    w("};")
    w("struct Text {")
    w("\tconst char* key;")
    w("\tconst char* text;")
    w("};")
    w("struct PresetHeight {")
    w("\tconst char* preset;")
    w("\tint         height;")
    w("};")
    w("struct Footprint {")
    w("\tconst char* option; // the upscaler's menu-file value")
    w("\tint         render, output, mib;")
    w("};")
    w("struct CountsAs {")
    w("\tconst char* option; // an upscaler that is not measured, and the one whose footprint is taken for the question whether it fits")
    w("\tconst char* as;")
    w("};")
    w("struct Cost {")
    w("\tconst char* row;")
    w("\tconst char* option; // the menu-file value")
    w("\tconst char* title;")
    w("\tconst char* what;")
    w("\tconst char* backend; // the HLX DLSS backend it was measured on (that row's value), or \"\"")
    w("\tdouble      ms;  // < 0: not measured")
    w("\tint         mib; // < 0: not measured")
    w("\tint         n;")
    w("\tconst char* source;")
    w("};")
    w("struct Title {")
    w("\tconst char* title;")
    w("\tconst char* name;")
    w("\tconst char* region_of;  // another region's ID of the same game (its features and costs are keyed by that one), or \"\"")
    w("};")
    w("")
    for name, on in cat["switches"].items():
        w("inline constexpr bool k%s = %s; // that switch, where nobody has set it" % (enumerator(name.removeprefix("KYTY_").lower()) + "On", "true" if on else "false"))
    w("inline constexpr Group kGroups[] = {")
    for g in cat["groups"]:
        w("    {%s, %s}," % (cstr(g["key"]), cstr(g["label"])))
    w("};")
    for r in cat["rows"]:
        if not r["options"]:
            continue
        w("inline constexpr Option kOptions_%s[] = {" % ident(r["key"]))
        for o in r["options"]:
            keeps = ", " + cstr(o["description_keeps_speed"]) if o.get("description_keeps_speed") else ""
            w("    {%s, %s, %s, %s, %s%s}," % (cstr(o["key"]), cstr(o["value"]), cstr(o["label"]), cstr(o.get("description", "")), cstr(o.get("missing", "")), keeps))
        w("};")
    w("inline constexpr Row kRows[] = {")
    for r in cat["rows"]:
        opts = "kOptions_%s, %d" % (ident(r["key"]), len(r["options"])) if r["options"] else "nullptr, 0"
        w("    {%s, %s, %s, %s, %s, %s, %s}," % (cstr(r["key"]), cstr(r["label"]), cstr(r.get("alt_label")), cstr(r["group"]),
                                               cstr(r["menu_key"]), cstr(r["description"]), opts))
    w("};")
    w("inline constexpr Text kReasons[] = {")
    for x in cat["reasons"]:
        w("    {%s, %s}," % (cstr(x["code"]), cstr(x["text"])))
    w("};")
    w("inline constexpr Text kWhen[] = {")
    for x in cat["when"]:
        w("    {%s, %s}," % (cstr(x["key"]), cstr(x["text"])))
    w("};")
    w("inline constexpr PresetHeight kPresetHeights[] = {")
    for x in cat["preset_heights"]:
        w("    {%s, %d}," % (cstr(x["preset"]), x["height"]))
    w("};")
    m = cat["memory"]
    w("inline constexpr Footprint kUpscalerMiB[] = {")
    for x in m["upscaler"]:
        w("    {%s, %d, %d, %d}," % (cstr(x["option"]), x["render"], x["output"], x["mib"]))
    w("};")
    w("inline constexpr CountsAs kUpscalerMiBAs[] = {")
    for x in m["upscaler_as"]:
        w("    {%s, %s}," % (cstr(x["option"]), cstr(x["as"])))
    w("};")
    w("inline constexpr const char* kUpscalerMiBSource = %s;" % cstr(m["upscaler_source"]))
    w("inline constexpr int         kPssrMiB           = %d;" % m["pssr"])
    w("inline constexpr const char* kPssrSource        = %s;" % cstr(m["pssr_source"]))
    w("inline constexpr Title kTitles[] = {")
    for t in cat["titles"]:
        w("    {%s, %s, %s}," % (cstr(t["title"]), cstr(t["name"]), cstr(t.get("region_of", ""))))
    w("};")
    w("// The ID a title's features are keyed by: the one of the region it is a copy of (catalog \"region_of\"), else its own.")
    w("// Each feature still checks the version and the executable's bytes itself (gaps.md G17).")
    w("inline constexpr const char* CanonicalTitle(const char* id) {")
    w("\tfor (const auto& t: kTitles) {")
    w("\t\tconst char *a = t.title, *b = id;")
    w("\t\twhile (*a != '\\0' && *a == *b) {")
    w("\t\t\ta++;")
    w("\t\t\tb++;")
    w("\t\t}")
    w("\t\tif (*a == *b && t.region_of[0] != '\\0') return t.region_of;")
    w("\t}")
    w("\treturn id;")
    w("}")
    w("inline constexpr Cost kCosts[] = {")
    for c in cat["costs"]:
        w("    {%s, %s, %s, %s, %s, %s, %s, %d, %s}," % (cstr(c["row"]), cstr(c["option"]), cstr(c["title"]), cstr(c["case"]),
                                                      cstr(c.get("backend", "")), num(c.get("ms"), "-1.0"), num(c.get("mib"), "-1"), c["n"], cstr(c["source"])))
    w("};")
    w("")
    w("} // namespace Picture::Control::Catalog")
    return "\n".join(L) + "\n"


def enumerator(code):
    return "".join(part.capitalize() for part in code.split("_"))


def reasons_header(cat):
    """fallbackReasons.h: the codes as an enumeration, and a table with its order."""
    reasons = cat["fallback_reasons"]
    return ("// Generated by tools/image-options/gen_image_options.py from beta/image-options.json: do not edit by hand.\n"
            "// Why a choice does not run as asked (\"fallback_reasons\"). Code decides by the enumerator, never by a text.\n"
            "#pragma once\n#include <cstdint>\n\nnamespace Picture::Control {\n\n"
            "enum class Because : uint8_t {\n\tNone, // nothing is known, or there is nothing to say\n"
            + "".join("\t%s,\n" % enumerator(x["code"]) for x in reasons)
            + "\tCount\n};\n\nnamespace Catalog {\nstruct FallbackReason {\n"
            "\tconst char* code; // in KYTY_FALLBACKS and the plan file\n"
            "\tconst char* brief; // two or three words, after a colon. {x}: what Cause::detail has\n"
            "\tconst char* text; // the same as sentences, without the last full stop\n};\n"
            "inline constexpr FallbackReason kFallbackReasons[] = { // by Because\n    {\"\", \"\", \"\"},\n"
            + "".join("    {%s, %s, %s},\n" % (cstr(x["code"]), cstr(x["short"]), cstr(x["text"])) for x in reasons)
            + "};\n} // namespace Catalog\n\n} // namespace Picture::Control\n")


def switch_lines(cat):
    return "SWITCHES = %r  # what each is where nobody has set it\n" % (cat["switches"],)


def run_script_lines(cat):
    """The part of the run script: Python, in single quotes (the script is a heredoc of the shell's, with quotes of its own)."""
    options = {r["key"]: r["options"] for r in cat["rows"]}
    outputs = tuple(sorted((o["value"] for o in options["output"] if o["value"]), key=int, reverse=True))
    return ("UPSCALER_LABEL = {\n%s}\n" % "".join("    %r: %r,\n" % (o["value"], o["label"]) for o in options["upscaler"])
            + switch_lines(cat)
            + "KYTY_OUTPUTS = %r  # the outputs below 4K that Kyty's upscalers can fill\n" % (outputs,)
            + "FALLBACK_REASONS = {\n%s}\n" % "".join("    %r: (%s, %s),\n" % (x["code"], json.dumps(x["short"]), json.dumps(x["text"])) for x in cat["fallback_reasons"] if x.get("start")))


def plugin_lines(cat):
    """The part of main.py: every row that a menu file has a line for, with its options' values ("": no line)."""
    values = {}
    for r in cat["rows"]:  # (several rows of steps can share a key with the one that has the options)
        values.setdefault(r["menu_key"], [])
        values[r["menu_key"]] += [o["value"] for o in r["options"]]
    lines = ["    %s: (%s),\n" % (json.dumps(k), ", ".join(json.dumps(v) for v in vs) + ("," if len(vs) == 1 else "")) for k, vs in values.items()]
    return switch_lines(cat) + "IMAGE_ROWS = {\n%s}\n" % "".join(lines)


def flag_lines(cat):
    """The switches as rows of the flag manager, with what each is where nobody has set it."""
    return "".join('          f("%s", "%s", "%s", "%s"),\n' % (name, cat["switch_rows"][name]["label"], "On" if on else "Off", cat["switch_rows"][name]["text"])
                   for name, on in cat["switches"].items())


def with_lines(text, lines, comment="# "):
    """The file `text` with these lines between its marks; None without the marks, or with more than one pair."""
    begin, end = (comment + m.removeprefix("# ") for m in (BEGIN, END))
    if text.count(begin) != 1 or text.count(end) != 1 or text.index(begin) > text.index(end):
        return None
    return text[:text.index(begin) + len(begin)] + lines + text[text.index(end):]


def main(argv):
    check = "--check" in argv
    args = [a for a in argv if a != "--check"]
    root = args[0] if args else os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
    with open(os.path.join(root, SOURCE), encoding="utf-8") as f:
        source = f.read()
    cat = json.loads(source)
    if faults(cat):
        print("\n".join(SOURCE + ": " + x for x in faults(cat)))
        return 1
    outputs = {HEADER: generate(cat), REASONS: reasons_header(cat), DECKY: source}
    for name, lines, comment in ((RUN_SCRIPT, run_script_lines(cat), "# "), (PLUGIN, plugin_lines(cat), "# "), (FLAGS, flag_lines(cat), IN_TS)):
        with open(os.path.join(root, name), encoding="utf-8", newline="") as f:
            outputs[name] = with_lines(f.read(), lines, comment)
        if outputs[name] is None:
            print("%s: not one pair of the lines %r and %r" % (name, BEGIN.strip(), END.strip()))
            return 1
    if check:
        bad = 0
        for name, text in outputs.items():
            try:
                with open(os.path.join(root, name), encoding="utf-8", newline="") as f:
                    same = f.read() == text
            except OSError:
                same = False
            bad += 0 if same else 1
            print("%s: %s" % (name, "matches" if same else "differs from %s: run %s" % (SOURCE, os.path.basename(__file__))))
        return 1 if bad else 0
    for name, text in outputs.items():
        with open(os.path.join(root, name), "w", encoding="utf-8", newline="") as f:
            f.write(text)
        print("wrote " + name)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

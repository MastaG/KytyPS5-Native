#!/usr/bin/env python3
"""KytyLink's service: switches it on and off and writes the list of titles that it shows.

Usage: kytyps5-link.py on | off | list [--decky] [--no-look]

on     writes the switch, the list and the unit (kytylink.service, of the user's systemd), and starts it.
off    removes the switch first, by which the service knows that it was switched off, then stops it and removes unit,
       list and the small copies of the titles' pictures. What stays is the pairing.
list   brings list and unit up to date when KytyLink is on, and starts the service when it is down. Else it removes what an
       "off" that was cut short has left.

It runs as the player, never as root: the Decky plugin starts it so, and kytyps5-run.sh --kytylink on|off without Decky.
The Kyty is the one beside this file.

The list is kytylink.d/titles.json (KytyLink's docs/SERVICE.md): the games of the games folder, and of Steam's shortcuts
that start Kyty. --decky: the plugin says on standard input what it knows better, as JSON:
  {"folder": <games folder>, "games": {<title id>: {"appid", "keep_steam"}}, "shortcuts": [{"path", "appid"}]}
Beside what the service reads, a title has "archive" (size and time of a .zar, whose name need not be read again) and "looked"
(the same of the program that was asked whether it supports VR). --no-look: leaves those that were not asked yet for the next time;
Kyty reads a game's whole program for it.

The exit status is 1 when something asked for was not done, with one line for the player on standard error."""
import contextlib
import fcntl
import json
import mmap
import os
import re
import shlex
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.realpath(__file__))
PROGRAM = os.path.join(HERE, "kyty_emulator")
MARK = b"KytyLink: ready at "  # in the log of a Kyty that is built with it (link/host.cpp)
OPTION = "--link-service"
HOME = os.path.expanduser("~")
CONFIG_HOME = os.environ.get("XDG_CONFIG_HOME") or os.path.join(HOME, ".config")
CONFIG = os.path.join(CONFIG_HOME, "KytyPS5-Native")
SHARE = os.path.join(os.environ.get("XDG_DATA_HOME") or os.path.join(HOME, ".local/share"), "KytyPS5-Native")
SWITCH = os.path.join(CONFIG, "kytylink")
FOLDER = os.path.join(CONFIG, "kytylink.d")
TITLES = os.path.join(FOLDER, "titles.json")
ART = os.path.join(os.environ.get("XDG_CACHE_HOME") or os.path.join(HOME, ".cache"), "KytyPS5-Native/link-art")  # (link_service/service.cpp)
UNIT = "kytylink.service"
UNITS = os.path.join(CONFIG_HOME, "systemd/user")
UNIT_FILE = os.path.join(UNITS, UNIT)
WANTED = os.path.join(UNITS, "default.target.wants", UNIT)
STEAM = (os.path.join(HOME, ".local/share/Steam"), os.path.join(HOME, ".steam/steam"))
PROC = "/proc"
MOST_TITLES, MOST_BYTES = 1000, 1 << 20
LOOK_SAVES_S = 30  # so often what the looks for VR found is written, for they may be cut short
TITLE_ID = re.compile(r"[A-Za-z0-9_][A-Za-z0-9_-]{0,31}")
OPTIONS = re.compile(r"--keep-steam|--console-language=\d{1,2}|--addcont-dir=/.+")
KYTY_EXE = re.compile(r"KytyPS5-Native[^/]*\.AppImage$|/kytyps5-[\w.-]*run(\.sh)?$|/kyty_emulator$", re.I)  # (as decky-plugin/src/steamapps.ts)


class Failed(Exception):
    """Why something was not done, for the player."""


# --- files ---------------------------------------------------------------------------------------------------------------


def write(path, text, mode):
    """Whole or not at all; nothing when it holds that already. Whether it was written."""
    with contextlib.suppress(OSError, UnicodeDecodeError), open(path, encoding="utf-8") as f:
        if f.read() == text:
            return False
    new = path + ".new"
    remove(new)
    with os.fdopen(os.open(new, os.O_WRONLY | os.O_CREAT | os.O_EXCL, mode), "w", encoding="utf-8") as f:
        f.write(text)
        f.flush()
        os.fsync(f.fileno())
    os.replace(new, path)
    return True


def remove(path):
    with contextlib.suppress(FileNotFoundError):
        os.remove(path)


@contextlib.contextmanager
def alone():
    """One at a time writes what is here: a list that took long must not come back after "off". By a lock on the folder, so nothing is left of it."""
    os.makedirs(CONFIG, exist_ok=True)
    fd = os.open(CONFIG, os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX)
        yield
    finally:
        os.close(fd)


def is_on():
    try:
        with open(SWITCH, encoding="utf-8", errors="replace") as f:
            return "".join(f.readline().split()) == "network"
    except OSError:
        return False


def stamp(path):
    try:
        st = os.stat(path)
    except OSError:
        return ""
    return "%d-%d" % (st.st_size, st.st_mtime_ns)


# --- the unit --------------------------------------------------------------------------------------------------------------


def has_service():
    """Whether this Kyty has KytyLink and its service. One that is built without it knows the option as well, and ends."""
    try:
        with open(PROGRAM, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as m:
            return m.find(MARK) >= 0 and m.find(OPTION.encode()) >= 0
    except (OSError, ValueError):  # (ValueError: empty)
        return False


def unit_text(program):
    if re.search(r"[\x00-\x1f\\\"']", program):  # systemd takes no program with one of these in its path, however it is written
        raise Failed("Service: no unit for " + repr(program))
    return f"""# KytyLink's service, made by {os.path.basename(__file__)} when KytyLink is switched on, and removed when it is switched off.
[Unit]
Description=KytyLink
StartLimitIntervalSec=0

[Service]
Type=simple
ExecStart="{program.replace("%", "%%")}" {OPTION}
Restart=always
RestartSec=1
TimeoutStopSec=10
NoNewPrivileges=yes
MemoryMax=192M
TasksMax=32

[Install]
WantedBy=default.target
"""


def systemctl(*words):
    env = dict(os.environ)
    env.setdefault("XDG_RUNTIME_DIR", "/run/user/%d" % os.getuid())
    try:
        p = subprocess.run(["systemctl", "--user", *words], env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           text=True, errors="replace", timeout=30)
    except (OSError, subprocess.TimeoutExpired) as e:
        raise Failed("Service: %s" % e) from None
    if p.returncode != 0:
        raise Failed("Service: " + (p.stdout.strip().splitlines() or ["systemctl %s: %d" % (words[0], p.returncode)])[-1])


def start_unit():
    os.makedirs(UNITS, exist_ok=True)
    another = write(UNIT_FILE, unit_text(PROGRAM), 0o644)
    if another:
        try:
            systemctl("daemon-reload")
        except Failed:
            remove(UNIT_FILE)  # else the next time would take it for known
            raise
    if not os.path.islink(WANTED):
        systemctl("enable", UNIT)
    systemctl("restart" if another else "start", UNIT)


def remove_unit():
    """Files go also when systemd does not answer: then nothing of the user's runs."""
    if not (os.path.lexists(UNIT_FILE) or os.path.lexists(WANTED)):
        return
    why = None
    try:
        systemctl("disable", "--now", UNIT)
    except Failed as e:
        why = e
    for path in (WANTED, UNIT_FILE, UNIT_FILE + ".new"):
        remove(path)
    systemctl("daemon-reload")
    if why:
        raise why


def remove_all():
    for path in (TITLES, TITLES + ".new", SWITCH + ".new"):
        remove(path)
    try:
        remove_unit()
    finally:
        shutil.rmtree(ART, ignore_errors=True)  # after the service, which writes there


# --- Steam's shortcuts ------------------------------------------------------------------------------------------------------


def vdf(data):
    """Steam's binary form, as dicts with their keys in lower case."""
    at = 0

    def word():
        nonlocal at
        end = data.index(b"\0", at)
        text = data[at:end].decode("utf-8", "replace")
        at = end + 1
        return text

    top = {}
    stack = [top]
    while at < len(data):
        kind = data[at]
        at += 1
        if kind == 8:
            stack.pop()
            if not stack:
                break
            continue
        key = word().lower()
        if kind == 0:
            stack[-1][key] = {}
            stack.append(stack[-1][key])
        elif kind == 1:
            stack[-1][key] = word()
        elif kind in (2, 3, 7):
            size = 8 if kind == 7 else 4
            stack[-1][key] = int.from_bytes(data[at:at + size], "little")
            at += size
        else:
            raise ValueError("kind %d" % kind)
    return top


def shortcuts_file():
    """That of the account that Steam signs in; without one that is known, the newest."""
    for steam in STEAM:
        found = {}
        with contextlib.suppress(OSError):
            for user in os.listdir(os.path.join(steam, "userdata")):
                path = os.path.join(steam, "userdata", user, "config/shortcuts.vdf")
                if stamp(path):
                    found[user] = path
        if not found:
            continue
        with contextlib.suppress(OSError), open(os.path.join(steam, "config/loginusers.vdf"), encoding="utf-8", errors="replace") as f:
            for user, facts in re.findall(r'"(\d{17})"\s*\{([^{}]*)\}', f.read(1 << 20)):
                if re.search(r'"mostrecent"\s*"1"', facts, re.I):
                    path = found.get(str(int(user) & 0xffffffff))
                    if path:
                        return path
        return max(found.values(), key=os.path.getmtime)
    return None


def options_of(words):
    return [w for w in words if OPTIONS.fullmatch(w)]


def steam_shortcuts():
    """[(game, number of the shortcut, options)] of those that start Kyty, whoever made them."""
    path = shortcuts_file()
    if path is None:
        return []
    try:
        with open(path, "rb") as f:
            entries = vdf(f.read(16 << 20)).get("shortcuts", {})
    except (OSError, ValueError, IndexError) as e:
        print("Steam's shortcuts: %s" % e, file=sys.stderr)
        return []
    out = []
    for entry in entries.values() if isinstance(entries, dict) else ():
        exe, line = (entry.get("exe"), entry.get("launchoptions")) if isinstance(entry, dict) else (None, None)
        if not isinstance(exe, str) or not isinstance(line, str) or not KYTY_EXE.search(exe.strip().strip('"')):
            continue
        try:
            words = shlex.split(line)
        except ValueError:
            continue
        if words and words[0].startswith("/"):
            number = entry.get("appid")
            out.append((os.path.normpath(words[0]), number if isinstance(number, int) else 0, options_of(words[1:])))
    return out


def steam_id(number):
    """What steam://rungameid/ takes for a shortcut."""
    return str((number & 0xffffffff) << 32 | 0x02000000)


# --- the titles ---------------------------------------------------------------------------------------------------------------


def overlaid(path, tid, name):
    """A file of a game's as the game gets it: <title id>.overlay beside it goes before its own."""
    over = os.path.join(os.path.dirname(path), tid + ".overlay", name)
    return over if os.path.isfile(over) else os.path.join(path, name)


def param(path):
    """The game's param.json; None: it cannot be read, or this is no game."""
    try:
        if path.endswith(".zar"):
            data = subprocess.run([PROGRAM, "--zar-cat", path, "sce_sys/param.json"], stdin=subprocess.DEVNULL, capture_output=True, timeout=60, check=True).stdout
        else:
            with open(os.path.join(path, "sce_sys/param.json"), "rb") as f:
                data = f.read(1 << 20)
            tid = str(json.loads(data).get("titleId") or "")
            if TITLE_ID.fullmatch(tid):
                with open(overlaid(path, tid, "sce_sys/param.json"), "rb") as f:
                    data = f.read(1 << 20)
        found = json.loads(data)
    except (OSError, ValueError, AttributeError, subprocess.SubprocessError):
        return None
    return found if isinstance(found, dict) else None


def name_of(about):
    texts = about.get("localizedParameters")
    texts = texts if isinstance(texts, dict) else {}
    of = texts.get(texts.get("defaultLanguage")) if isinstance(texts.get("defaultLanguage"), str) else None
    of = of if isinstance(of, dict) else texts.get("en-US")
    name = of.get("titleName") if isinstance(of, dict) else None
    name = re.sub(r"[®™©]", "", name) if isinstance(name, str) else ""
    return " ".join("".join(c if c.isprintable() else " " for c in name).split())


def program_stamp(path, tid):
    """Of what is asked for VR: another one is asked again."""
    if path.endswith(".zar"):
        over = overlaid(path, tid, "eboot.bin")
        return stamp(over if os.path.isfile(over) else path)
    return stamp(overlaid(path, tid, "eboot.bin"))


def last_played(tid):
    """When its log was written last."""
    try:
        return int(os.stat(os.path.join(SHARE, "logs", tid + ".log")).st_mtime)
    except OSError:
        return 0


def read_titles():
    try:
        with open(TITLES, encoding="utf-8") as f:
            titles = json.load(f)["titles"]
        return [t for t in titles if isinstance(t["id"], str) and isinstance(t["path"], str)]
    except (OSError, ValueError, KeyError, TypeError):
        return []


def write_titles(titles):
    titles = titles[:MOST_TITLES]
    while True:
        text = json.dumps({"version": 1, "titles": titles}, ensure_ascii=False, separators=(",", ":")) + "\n"
        size = len(text.encode("utf-8"))
        if size <= MOST_BYTES:
            break
        titles = titles[:len(titles) * MOST_BYTES // size]
    with contextlib.suppress(FileExistsError):
        os.mkdir(FOLDER, 0o700)
    write(TITLES, text, 0o600)


def find_titles(known):
    """All there are, those that were played last first. `known`: what the plugin says."""
    before = {t["path"]: t for t in read_titles()}
    shortcuts = steam_shortcuts()
    by_path = {}
    for path, number, options in shortcuts:
        by_path.setdefault(path, (number, options))
    for s in known.get("shortcuts") or []:  # Steam may not have written them down yet
        by_path.setdefault(os.path.normpath(s["path"]), (s["appid"], []))
    by_number = {number: options for _, number, options in shortcuts}
    folder = os.path.normpath(known.get("folder") or os.path.join(HOME, "Games"))
    try:
        there = [os.path.join(folder, e) for e in sorted(os.listdir(folder), key=lambda e: (e.endswith(".zar"), e))]
    except OSError:
        there = []
    # What was on the list and is not there: a drive that is not mounted now, or Steam still has it.
    away = {p for p in before if not os.path.exists(p) and (p in by_path or not os.path.isdir(os.path.dirname(p)))}
    titles = {}
    for path in dict.fromkeys(there + list(by_path) + sorted(away)):
        zar, was = path.endswith(".zar"), before.get(path)
        archive = stamp(path) if zar else ""
        if path in away or (was and zar and archive and was.get("archive") == archive):
            tid, name = was["id"], was.get("name")
        else:
            if zar != os.path.isfile(path):
                continue
            about = param(path)
            if about is not None:
                tid, name = about.get("titleId") or os.path.basename(path).removesuffix(".zar"), name_of(about)
            elif was and zar:  # it cannot be read for a moment: Kyty is being renewed
                tid, name = was["id"], was.get("name")
            else:
                continue
        if not isinstance(tid, str) or not TITLE_ID.fullmatch(tid) or tid in titles:
            continue
        t = {"id": tid, "name": name or tid, "path": path}
        number, options = by_path.get(path, (0, []))
        own = (known.get("games") or {}).get(tid)
        if own and own.get("appid"):
            number = own["appid"]
            options = [o for o in by_number.get(number, options) if o != "--keep-steam"] + (["--keep-steam"] if own.get("keep_steam") else [])
        if number:
            t["steam"] = steam_id(number)
        t["options"] = options
        looked = was.get("looked", "") if was else ""
        same = path in away or looked == program_stamp(path, tid)
        # (it has the setting when one of the game's other modules needs a headset, which only the game that runs can say)
        t["vr"] = bool(same and was and was.get("vr")) or os.path.isfile(os.path.join(CONFIG, "vr", tid))
        t["last_played"] = last_played(tid)
        if archive and zar:
            t["archive"] = archive
        if same and looked:
            t["looked"] = looked
        titles[tid] = t
    return sorted(titles.values(), key=lambda t: (-t["last_played"], t["name"].casefold(), t["id"]))


def game_runs():
    for pid in filter(str.isdigit, os.listdir(PROC)):
        with contextlib.suppress(OSError):
            with open(os.path.join(PROC, pid, "comm")) as f:
                if f.read() != "kyty_emulator\n":
                    continue
            with open(os.path.join(PROC, pid, "cmdline"), "rb") as f:
                if f.read().split(b"\0")[1:2] not in ([OPTION.encode()], [b"--zar-cat"], [b"--supports-vr"]):
                    return True
    return False


def look():
    """Asks Kyty of each title that it was not asked of yet whether it supports VR, one after the other, and never beside a game."""
    found, since = {}, time.monotonic()

    def save():
        with alone():
            titles = read_titles()
            for t in titles:
                if (t["id"], t["path"]) in found:
                    vr, looked = found[t["id"], t["path"]]
                    t.update(vr=vr or bool(t.get("vr")), looked=looked)
            if is_on() and found:
                write_titles(titles)

    for t in read_titles():
        now = program_stamp(t["path"], t["id"])
        if not now or t.get("looked") == now:
            continue
        if not is_on() or game_runs():
            break
        try:
            p = subprocess.run(["nice", "-n", "19", PROGRAM, "--supports-vr", t["path"]], stdin=subprocess.DEVNULL, capture_output=True, text=True,
                               errors="replace", timeout=120)
        except (OSError, subprocess.SubprocessError):
            continue
        word = p.stdout.split()[-1:]
        if p.returncode == 0 and word in (["yes"], ["no"]):
            found[t["id"], t["path"]] = (word == ["yes"], now)
        if time.monotonic() - since > LOOK_SAVES_S:
            save()
            since = time.monotonic()
    save()


# --- on, off, list --------------------------------------------------------------------------------------------------------------


def bring_up(known):
    titles = find_titles(known)  # (this may take a while)
    with alone():
        if not is_on():
            remove_all()
            raise Failed("Switched off meanwhile")
        write_titles(titles)
        start_unit()


def switch_on(known):
    if not has_service():
        raise Failed("Not in this Kyty")
    with alone():
        write(SWITCH, "network\n", 0o644)
    bring_up(known)


def switch_off():
    with alone():
        remove(SWITCH)
        remove_all()


def renew(known):
    if is_on() and has_service():
        bring_up(known)
        return
    with alone():  # off, or this Kyty has no service: then each title has its own door, as before there was one
        if not is_on() or not has_service():
            remove_all()


def main(args):
    os.umask(0o022)
    word, rest = (args[0], args[1:]) if args else ("", [])
    if word not in ("on", "off", "list") or set(rest) - {"--decky", "--no-look"}:
        print(__doc__.split("\n\n")[1], file=sys.stderr)
        return 2
    if os.geteuid() == 0:
        print("Not as root", file=sys.stderr)
        return 1
    try:
        known = json.load(sys.stdin) if "--decky" in rest else {}
        {"on": lambda: switch_on(known), "off": switch_off, "list": lambda: renew(known)}[word]()
    except (Failed, OSError) as e:
        print(e, file=sys.stderr)
        return 1
    print("KytyLink: " + ("on" if is_on() else "off"), flush=True)
    if word != "off" and "--no-look" not in rest and is_on():
        look()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

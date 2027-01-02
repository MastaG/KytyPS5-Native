#!/usr/bin/env python3
import argparse
import os
import shutil
import signal
import struct
import sys
import time
import urllib.error
import zipfile

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from kytyps5_mako import fetch, sha256, write_status

INTEL = "https://raw.githubusercontent.com/intel/xess/8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0"
UNLOCKER = "https://raw.githubusercontent.com/dashdogy/MFG-Unlocker/v1.7.3"
PACKAGE = "MFGUnlocker-v1.7.3.zip"
PACKAGE_URL = "https://github.com/dashdogy/MFG-Unlocker/releases/download/v1.7.3/" + PACKAGE
PACKAGE_SIZE = 5365303
PACKAGE_SHA = "004a22747fd00aa0ea906b5d9a6f2f7ef35578631b7f3849da73cba811cd1222"
CARRIER = "MFGUnlocker.dll"
CARRIER_SHA = "ae31d1d40ad47c017e7a61c94b40ee828475ebc544bf4a84711c70b7fa46db7c"
PROGRAMS = "xefg-vulkan.bin"
PROGRAMS_SIZE = 5365304
PROGRAMS_SHA = "daee2cdffd826c2d6158c2104a49228e8e28d246cc1e9c0d7c5c06827da21963"
FILES = {
    "libxess_fg.dll": (INTEL + "/bin/libxess_fg.dll", 22957432, "ec5e0c65e075570c6ede72618bb666d0be0c2e10b2ea9762c0fe8cb8e375ab27"),
    "LICENSE.txt": (INTEL + "/LICENSE.txt", 4194, "784be42c39a4a4d03cf85d88e15e59d75828fca773ce45b8dbfffbd7eaf208df"),
    "third-party-programs.txt": (INTEL + "/third-party-programs.txt", 35788, "e8d8899dbfc4de0e8ca25560be9358e03c1405d7c956d20a1838c3c709b9b51c"),
    "LICENSE": (UNLOCKER + "/LICENSE", 1071, "433da96087fd9b91afd44c6350ca92da53167c9636a0a71e428f71036d8c372f"),
    "NOTICE.md": (UNLOCKER + "/NOTICE.md", 1110, "5e62fd8b80e448996c61db08e8cfaa623b2152c39172056fede57556ecb6ec8f"),
    PACKAGE: (PACKAGE_URL, PACKAGE_SIZE, PACKAGE_SHA),
}
COUNT, ENTRY = 83, 40
TABLE, BINDINGS, CODE, IMAGE_BASE = 0x54DA90, 0x54D300, 0xA00298, 0x180001200


def default_dir():
    data = os.environ.get("XDG_DATA_HOME", "")
    base = data if data.startswith("/") else os.path.join(os.path.expanduser("~"), ".local", "share")
    return os.path.join(base, "KytyPS5-Native", "xefg")


def total_size(files=None):
    return sum(size for _, size, _ in (files or FILES).values())


def extract(image):
    out, code = bytearray(), CODE
    for i in range(COUNT):
        at = TABLE + i * ENTRY
        name = struct.unpack_from("<Q", image, at)[0] - IMAGE_BASE
        size, _, first, count = struct.unpack_from("<4I", image, at + 24)
        bindings = BINDINGS + first * 4
        out += image[name:name + 64]
        out += image[at + 8:at + 12] + image[at + 24:at + 32] + image[at + 36:at + 40]
        out += image[bindings:bindings + count * 4]
        out += image[code:code + size]
        code = (code + size + 7) & ~7
    return bytes(out)


def programs_from(package, path):
    with zipfile.ZipFile(package) as z:
        carrier = path + ".dll"
        with z.open(CARRIER) as source, open(carrier, "wb") as f:
            shutil.copyfileobj(source, f)
    try:
        if sha256(carrier) != CARRIER_SHA:
            raise ValueError(f"{CARRIER} is not the expected file: nothing changed")
        with open(carrier, "rb") as f:
            data = extract(f.read())
    finally:
        os.remove(carrier)
    with open(path, "wb") as f:
        f.write(data)
    if sha256(path) != PROGRAMS_SHA:
        raise ValueError(f"{PROGRAMS} is not the expected file: nothing changed")


def status(d):
    wanted = {name: (size, sha) for name, (_, size, sha) in FILES.items() if name != PACKAGE}
    wanted[PROGRAMS] = (PROGRAMS_SIZE, PROGRAMS_SHA)
    ok = True
    for name, (size, sha) in wanted.items():
        path = os.path.join(d, name)
        try:
            ok = ok and os.path.getsize(path) == size and sha256(path) == sha
        except OSError:
            ok = False
    return {"installed": os.path.isdir(d), "ok": ok}


def install(d, get=None, progress=None, accepted_in="", unpack=None):
    get, unpack, total = get or fetch, unpack or programs_from, total_size()
    new, old = d + ".new", d + ".old"
    shutil.rmtree(new, ignore_errors=True)
    if os.path.lexists(old) and not os.path.lexists(d):
        os.rename(old, d)
    shutil.rmtree(old, ignore_errors=True)
    os.makedirs(new)
    try:
        done = 0
        for name, (url, size, sha) in FILES.items():
            path = os.path.join(new, name)

            def on_bytes(n, base=done, name=name):
                if progress:
                    progress(min(base + n, total), total, name)

            on_bytes(0)
            get(url, path, on_bytes)
            got = os.path.getsize(path)
            if got != size or sha256(path) != sha:
                raise ValueError(f"{name} is not the expected file ({got} bytes): nothing changed")
            done += size
        package = os.path.join(new, PACKAGE)
        unpack(package, os.path.join(new, PROGRAMS))
        os.remove(package)
        with open(os.path.join(new, "SOURCE.txt"), "w") as f:
            f.write(f"Intel XeSS Frame Generation (libxess_fg.dll) from {INTEL}, see LICENSE.txt.\n"
                    f"{PROGRAMS}: taken from {PACKAGE_URL}, see LICENSE and NOTICE.md.\n"
                    f"Downloaded on {time.strftime('%Y-%m-%d %H:%M:%S %z')}, after the licences were accepted in {accepted_in}. "
                    f"Not part of KytyPS5-Native.\n")
        for name in os.listdir(new):
            os.chmod(os.path.join(new, name), 0o644)
        if os.path.lexists(d):
            os.rename(d, old)
        try:
            os.rename(new, d)
        except OSError:
            if os.path.lexists(old):
                os.rename(old, d)
            raise
    finally:
        shutil.rmtree(new, ignore_errors=True)
        if os.path.lexists(d):
            shutil.rmtree(old, ignore_errors=True)
    return status(d)


def run_install(d, status_path, accepted_in, get=None, unpack=None):
    last = [0.0]

    def progress(done, total, name):
        now = time.monotonic()
        if done == total or now - last[0] >= 0.1:
            last[0] = now
            write_status(status_path, f"running {done} {total} {name}")

    try:
        os.makedirs(os.path.dirname(d), exist_ok=True)
        write_status(status_path, f"running 0 {total_size()} -")
        if not install(d, get=get, progress=progress, accepted_in=accepted_in, unpack=unpack)["ok"]:
            raise ValueError("the files do not match after the download")
    except KeyboardInterrupt:
        write_status(status_path, "error cancelled: nothing changed")
        return 1
    except Exception as e:
        reason = str(e) or type(e).__name__
        if isinstance(e, urllib.error.HTTPError):
            reason = f"the server answered {e.code} {e.reason}"
        elif isinstance(e, urllib.error.URLError):
            reason = f"no connection ({e.reason})"
        write_status(status_path, f"error {reason}")
        print(f"Intel XeFG: {reason}", file=sys.stderr)
        return 1
    write_status(status_path, "ok Intel XeFG downloaded")
    print(f"Intel XeFG into {d} (licences accepted in {accepted_in})")
    return 0


def stop(*_):
    raise KeyboardInterrupt


def main(argv=None):
    a = argparse.ArgumentParser(description="Intel XeFG's files for KytyPS5-Native")
    a.add_argument("command", choices=("install", "status"))
    a.add_argument("--what", choices=("xefg",), default="xefg")
    a.add_argument("--dir", default=default_dir())
    a.add_argument("--status")
    a.add_argument("--accepted-in", default="KytyPS5-Native's in-game menu")
    o = a.parse_args(argv)
    if o.command == "status":
        s = status(o.dir)
        print(f"installed={int(s['installed'])} ok={int(s['ok'])} dir={o.dir}")
        return 0 if s["ok"] else 1
    if not o.status:
        a.error("install needs --status")
    signal.signal(signal.SIGTERM, stop)
    return run_install(o.dir, o.status, o.accepted_in)


if __name__ == "__main__":
    sys.exit(main())

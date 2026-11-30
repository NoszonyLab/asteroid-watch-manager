#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""watch-package-job with the opkg of the watch. Usage: opkg.py DIRECTORY_OF_PROGRAMS; root in a throwaway container."""
import os, shutil, signal, subprocess, sys, time
from packages import *

JOB = sys.argv[1] + "/watch-package-job"
STATE = "/var/tmp/state"
number = 0


def begin(op, name, package=None, version=""):
    global number
    number += 1
    shutil.rmtree(STATE, ignore_errors=True)
    os.makedirs(STATE)
    with open(STATE + "/job", "w") as f:
        f.write(f"id={number}\nop={op}\nname={name}\nversion={version}\n")
    if package:
        shutil.copy(package, STATE + "/job.ipk")


def run():
    r = subprocess.run([JOB, "--state", STATE], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
    assert r.returncode == 0 and b"Sanitizer" not in r.stdout, r
    assert not os.path.exists(STATE + "/job") and not os.path.exists("/var/lib/opkg/status.watch-packaged")
    return record(STATE + "/result")


def job(op, name, package=None, version=""):
    begin(op, name, package, version)
    return run()


def expect(result, code, text=""):
    assert result["code"] == code and text in str(result), result


def install(code, name, text="", **kw):
    path = make(name, **kw)
    expect(job("install", name, path, kw.get("version", "1.0")), code, text)
    return path


setup_opkg()
install("", "a")
assert status()["a"] == ("1.0", "installed")
install("", "a", version="1.1")
install("", "a", version="1.0")  # older
install("", "a", version="1.0")  # again
install("", "epoch", version="1:2.0-r0")
assert status()["epoch"] == ("1:2.0-r0", "installed")
install("", "epoch", version="0:3.0")
install("", "b", depends="a (>= 1.0)")
expect(job("remove", "a"), "opkg", "requires a")
assert status()["a"] == ("1.0", "installed")
install("opkg", "a", "requires a >= 1.0", version="0.9")
assert status()["a"] == ("1.0", "installed")
install("opkg", "c", "compatible architecture", arch="x86_64")
install("opkg", "d", "nosuch", depends="nosuch")
install("opkg", "r", "conflict", extra="Conflicts: a\n")
install("", "v", extra="Provides: virt\n")
install("", "g", depends="virt")
expect(job("remove", "v"), "opkg", "virt")
expect(job("remove", "g"), "")
expect(job("remove", "v"), "")
expect(job("remove", "never-there"), "")
# Scripts
install("opkg", "e", "status 3", scripts={"postinst": "exit 3"})
assert status()["e"] == ("1.0", "unpacked")
install("", "f")  # although opkg still fails, because of e
assert status()["f"] == ("1.0", "installed")
install("", "e")  # the same version, repaired
install("", "h", scripts={"prerm": "exit 4"})
expect(job("remove", "h"), "opkg", "prerm")
install("opkg", "h", "prerm")  # the old script stands in the way; nothing is forced
assert status()["h"] == ("1.0", "half-installed")
install("", "left", scripts={"postinst": "sleep 77 &"})  # a process that stays
subprocess.run(["pkill", "-f", "sleep 77"])
# Broken files
path = make("cut", size=50000)
with open(path, "r+b") as f:
    f.truncate(40000)
expect(job("install", "cut", path, "1.0"), "bad_file")
assert "cut" not in status()
# Somebody else runs opkg
slow = subprocess.Popen(["opkg", "install", make("slow", scripts={"postinst": "sleep 3"})], stdout=subprocess.DEVNULL)
time.sleep(1)
install("opkg", "k", "lock")
slow.wait()
install("", "k")
# The job is killed in the middle, with opkg or without
for kill_opkg in (True, False):
    path = make("i", scripts={"postinst": "sleep 2"})
    begin("install", "i", path, "1.0")
    p = subprocess.Popen([JOB, "--state", STATE], stdout=subprocess.DEVNULL)
    while (record(STATE + "/progress") or {}).get("stage") != "configure":
        assert p.poll() is None, record(STATE + "/result")
        time.sleep(0.01)
    if kill_opkg:
        subprocess.run(["pkill", "-9", "-x", "opkg"])
    p.kill()
    p.wait()
    if not kill_opkg:
        time.sleep(3)
    expect(run(), "interrupted" if kill_opkg else "")
    assert ("i" in status()) != kill_opkg
    assert {"a", "b", "f"} <= set(status())
# A full disk: what is measured before
if os.path.ismount("/small"):
    # opkg's list is on the small disk too
    shutil.rmtree("/small/opkg", ignore_errors=True)
    shutil.copytree("/var/lib/opkg", "/small/opkg")
    with open("/etc/opkg/opkg.conf", "w") as f:
        f.write("dest root /\noption lists_dir /small/opkg/lists\noption info_dir /small/opkg/info\noption status_file /small/opkg/status\n")
    shutil.rmtree("/var/lib/opkg")
    os.symlink("/small/opkg", "/var/lib/opkg")
    before = status()
    install("no_space", "big", size=200 << 10 << 10)
    assert status() == before
    # ... and what is not, as when something else fills it meanwhile: first where the files go, then where the list is
    hog = "head -c 1000000000 /dev/zero > %s/hog 2>/dev/null; exit 0"
    install("io", "fill", size=1 << 20, desktop=False, scripts={"preinst": hog % "/usr/share/t-fill"})
    os.unlink("/usr/share/t-fill/hog")
    assert status() == before, (before, status())
    # opkg reads its list before and writes it after the scripts
    # A list of which the last block is full, so that one more package needs another
    with open("/var/lib/opkg/status") as f:
        text = f.read()
    while len(text) < 4096 * 4 - 130:
        text += f"Package: pad{len(text)}\nVersion: 1\nStatus: install ok installed\nArchitecture: all\n\n"
    with open("/var/lib/opkg/status", "w") as f:
        f.write(text)
    for name in status():
        for kind in ("control", "list"):
            open(f"/var/lib/opkg/info/{name}.{kind}", "a").close()
    before = status()
    install("no_space", "full", desktop=False, scripts={"postinst": hog % "/small"})
    os.unlink("/small/hog")
    assert status() == before, set(before.items()) ^ set(status().items())
    install("", "after")
print("opkg: ok")

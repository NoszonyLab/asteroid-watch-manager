# SPDX-License-Identifier: GPL-3.0-or-later
"""Packages as opkg-build makes them, and an opkg configured as on the watch. For root in a throwaway container."""
import io, os, subprocess, tarfile

IPK = "/var/tmp/ipk"


def setup_opkg():
    os.makedirs("/etc/opkg", exist_ok=True)
    os.makedirs("/var/lib/opkg/info", exist_ok=True)
    os.makedirs(IPK, exist_ok=True)
    with open("/etc/opkg/arch.conf", "w") as f:
        f.write("arch all 1\narch noarch 11\narch armv7vehf-neon 41\n")
    with open("/etc/opkg/opkg.conf", "w") as f:
        f.write("dest root /\noption lists_dir /var/lib/opkg/lists\noption info_dir /var/lib/opkg/info\n"
                "option status_file /var/lib/opkg/status\n")
    open("/var/lib/opkg/status", "a").close()


def tar(files, mode):
    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode=mode, format=tarfile.GNU_FORMAT) as t:
        for name, (data, perm) in files.items():
            info = tarfile.TarInfo("./" + name)
            info.size, info.mode = len(data), perm
            t.addfile(info, io.BytesIO(data))
    return out.getvalue()


def make(name, version="1.0", arch="all", depends="", size=1000, desktop=True, scripts={}, extra="", files={}):
    control = f"Package: {name}\nVersion: {version}\nArchitecture: {arch}\nMaintainer: x\nSection: base\nDescription: x\n"
    if depends:
        control += f"Depends: {depends}\n"
    parts = {"control": ((control + extra).encode(), 0o644)}
    for script, text in scripts.items():
        parts[script] = (b"#!/bin/sh\n" + text.encode(), 0o755)
    data = {f"usr/share/t-{name}/blob": (os.urandom(size), 0o644)}
    if desktop:
        data[f"usr/share/applications/{name}.desktop"] = (f"[Desktop Entry]\nName=The {name}\nIcon=ios-{name}\n".encode(), 0o644)
    data.update(files)
    path = f"{IPK}/{name}_{version}_{arch}.ipk"
    work = path + ".d"
    os.makedirs(work, exist_ok=True)
    for file, content in (("debian-binary", b"2.0\n"), ("control.tar.gz", tar(parts, "w:gz")), ("data.tar.xz", tar(data, "w:xz"))):
        with open(f"{work}/{file}", "wb") as f:
            f.write(content)
    if os.path.exists(path):
        os.unlink(path)
    subprocess.run(["ar", "rc", path, "debian-binary", "control.tar.gz", "data.tar.xz"], cwd=work, check=True)
    return path


def status():
    out = {}
    with open("/var/lib/opkg/status") as f:
        for paragraph in f.read().split("\n\n"):
            fields = dict(line.split(": ", 1) for line in paragraph.splitlines() if ": " in line)
            if fields:
                out[fields["Package"]] = (fields["Version"], fields["Status"].split()[2])
    return out


def record(path):
    if not os.path.exists(path):
        return None
    with open(path) as f:
        return dict(line.rstrip("\n").split("=", 1) for line in f)

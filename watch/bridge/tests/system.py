#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""In a container of system.sh, as root"""
import os
import pathlib
import pwd
import re
import socket
import stat
import struct
import subprocess
import time

import cbor2

KEYS = pathlib.Path("/run/fresh/ssh")
FRESH = """PermitRootLogin prohibit-password
PasswordAuthentication no
PermitEmptyPasswords no
AllowUsers root ceres
AuthorizedKeysFile /run/fresh/ssh/%u
AuthorizedKeysCommand /bin/true
AuthorizedKeysCommandUser nobody
Include /run/fresh/sshd/*.conf
"""
PORT = "2222"


def run(*args, **options):
    return subprocess.run(args, capture_output=True, text=True, errors="replace", timeout=60, **options)


def must(*args, **options):
    r = run(*args, **options)
    assert r.returncode == 0, (args, r.stdout, r.stderr)
    return r.stdout.strip()


def until(condition, timeout=20):
    end = time.monotonic() + timeout
    while not condition():
        assert time.monotonic() < end, "timeout"
        time.sleep(0.05)


def ssh(user, *command, options=(), key="computer"):
    return ["ssh", "-F", "/dev/null", "-p", PORT, "-i", f"/tmp/keys/{key}", "-o", "IdentitiesOnly=yes", "-o", "BatchMode=yes", "-o", "UserKnownHostsFile=/tmp/keys/known",
            "-o", "StrictHostKeyChecking=accept-new", "-o", "LogLevel=ERROR", *options, f"{user}@127.0.0.1", *command]


class Computer:
    def __init__(self, *command, options=(), user="watchman"):
        self.process = subprocess.Popen(ssh(user, *command, options=options), stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
        self.parts, self.messages, self.id = {1: b"", 2: b""}, [], 0
        service, channel, value = self.packet()
        assert (service, channel) == (0, 2)
        self.greeting = cbor2.loads(value)

    def read(self, n):
        data = b""
        while len(data) < n:
            part = os.read(self.process.stdout.fileno(), n - len(data))
            assert part, self.process.stderr.read()
            data += part
        return data

    def packet(self):
        service, channel, size = struct.unpack("<BBH", self.read(4))
        return service, channel, self.read(size)

    def write(self, service, channel, value):
        os.write(self.process.stdin.fileno(), struct.pack("<BBH", service, channel, len(value)) + value)

    def ask(self, service, kind, body):
        self.id += 1
        body = cbor2.dumps(body)
        message = struct.pack("<HBH", len(body), kind, self.id) + body
        for i in range(0, len(message), 511):
            self.write(service, 1, bytes([(0 if i else 0x80) | i // 511]) + message[i:i + 511])
        while True:
            from_service, channel, value = self.packet()
            assert channel == 2
            self.parts[from_service] = (b"" if value[0] & 0x80 else self.parts[from_service]) + value[1:]
            data = self.parts[from_service]
            size, got, number = struct.unpack("<HBH", data[:5])
            if len(data) == size + 5 and number == self.id and from_service == service:
                return got, cbor2.loads(data[5:])

    def ok(self, service, kind, body):
        got, answer = self.ask(service, kind, body)
        assert got == kind | 0x80, answer
        return answer

    def close(self):
        self.process.stdin.close()
        code = self.process.wait(20)
        # It stays a little for what was begun
        until(lambda: len(run("pgrep", "-x", "watch-settings").stdout.split()) < 12)
        return code


def effective(user):
    return dict(line.split(" ", 1) for line in must("/usr/sbin/sshd", "-T", "-C", f"user={user},host=h,addr=10.0.0.1").splitlines() if " " in line)


def sshd(*files):
    """With these drop-ins beside ours"""
    directory = pathlib.Path("/etc/ssh/sshd_config.d")
    for f in directory.iterdir():
        if f.name != "50-watch-bridge.conf":
            f.unlink()
    for name, text in files:
        (directory / name).write_text(text)
    must("/usr/sbin/sshd", "-t")
    run("pkill", "-f", "sshd: /usr/sbin/sshd")
    until(lambda: socket.socket().connect_ex(("127.0.0.1", int(PORT))) != 0)
    must("/usr/sbin/sshd", "-p", PORT)
    until(lambda: socket.socket().connect_ex(("127.0.0.1", int(PORT))) == 0)


pathlib.Path("/var/lib/opkg").mkdir(parents=True)
pathlib.Path("/var/lib/opkg/status").touch()
must("make", "-s", "install")
must("systemctl", "daemon-reload")
pathlib.Path("/run/sshd").mkdir(exist_ok=True)
pathlib.Path("/tmp/keys").mkdir(mode=0o700)
must("ssh-keygen", "-A")
for name in ("computer", "other"):
    must("ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", f"/tmp/keys/{name}")
KEYS.mkdir(parents=True)
for user, name, mode in (("root", "other", 0o600), ("ceres", "other", 0o644), ("watchman", "computer", 0o644)):
    (KEYS / user).write_text(pathlib.Path(f"/tmp/keys/{name}.pub").read_text())
    (KEYS / user).chmod(mode)

# On a stock system nobody else is limited; behind the configuration of meta-fresh, with its password login on
stock = [("20-systemd-userdb.conf", "AuthorizedKeysCommand /usr/bin/userdbctl ssh-authorized-keys %u\nAuthorizedKeysCommandUser root\n"),
         ("60-keys.conf", "AuthorizedKeysFile /run/fresh/ssh/%u\nPasswordAuthentication yes\nPermitEmptyPasswords yes\n")]
pathlib.Path("/run/fresh/sshd").mkdir(parents=True)
pathlib.Path("/run/fresh/sshd/password.conf").write_text("Match User ceres\n    PasswordAuthentication yes\n    PermitEmptyPasswords yes\n")
fresh = [("10-fresh.conf", FRESH), stock[0]]
for files in (stock, fresh, [("90-fresh.conf", FRESH)]):
    sshd(*files)
    e = effective("watchman")
    assert e["forcecommand"] == "/usr/libexec/watch-bridge" and e["disableforwarding"] == "yes" and e["permittty"] == "no" and e["maxsessions"] == "1", e
    assert e["passwordauthentication"] == e["kbdinteractiveauthentication"] == "no" and e["authenticationmethods"] == "publickey" and e["permituserrc"] == "no", e
    assert e["clientaliveinterval"] == "0" and e["allowusers"] == "watchman", e
    for user in ("root", "ceres"):
        e = effective(user)
        assert e["forcecommand"] == "none" and e["disableforwarding"] == "no" and e["permittty"] == "yes" and e["authenticationmethods"] == "any" and e["maxsessions"] == "10", e
        assert must(*ssh(user, "id", "-un", key="other")) == user
        assert e.get("allowusers", "root") in ("root", "ceres"), e
    if files is not stock:
        assert effective("ceres")["passwordauthentication"] == "yes"
        assert "denied" in run(*ssh("nobody", "id")).stderr
    # The keys of one are not those of another
    # (the user of a stock system needs none)
    for user, key in (("watchman", "other"), ("root", "computer")):
        r = run(*ssh(user, "id", key=key, options=("-o", "PreferredAuthentications=publickey")))
        assert r.returncode == 255 and "denied" in r.stderr, (files, user, r)
    for method in ("password", "keyboard-interactive", "none", "hostbased"):
        r = run(*ssh("watchman", options=("-o", f"PreferredAuthentications={method}", "-o", "PubkeyAuthentication=no")))
        assert r.returncode == 255 and "denied (publickey)" in r.stderr, (method, r)
# Without the package: the user and its key are still there, and of no use; that of the file of sshd alone neither
for name in ("/usr/libexec/watch-bridge", "/etc/ssh/sshd_config.d/50-watch-bridge.conf"):
    must("mv", name, "/tmp/gone")
    sshd(*stock)
    for options in ((), ("-N", "-L", "40002:127.0.0.1:22"), ("-tt",)):
        process = subprocess.Popen(ssh("watchman", "id; echo shell", options=options), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            out = process.communicate(timeout=4)[0]
        except subprocess.TimeoutExpired:
            process.kill()
            out = process.communicate()[0]
        assert b"shell" not in out and b"uid" not in out, (name, options, out)
        if name == "/usr/libexec/watch-bridge":
            assert process.returncode == 255, (options, process.returncode)
    must("mv", "/tmp/gone", name)
sshd(*fresh)
assert effective("watchman")["unusedconnectiontimeout"] == "60"

# The sockets
user = ["sudo", "-u", "ceres", "env", "XDG_RUNTIME_DIR=/run/user/1000", "systemctl", "--user"]
setup = "/usr/libexec/watch-bridge-setup"


def active():
    until(lambda: must("systemctl", "is-active", "watch-packaged.service") == "active")
    return run("systemctl", "is-active", "watch-packaged.socket").stdout.strip() == "active" == run(*user, "is-active", "watch-settings.socket").stdout.strip() \
        and os.path.exists("/run/watch-manager-files/socket") and os.path.exists("/run/watch-manager/settings")


# As the scripts of the package: on a watch that runs, again for an upgrade, after the removal and once more, and after a restart of either
must("systemctl", "restart", "user@1000.service")
must("systemctl", "start", "watch-packaged.service")
for _ in range(8):
    must("sh", setup, "stop")
    must("sh", setup, "start")
    assert active()
must("sh", setup, "stop")
unit = "/usr/lib/systemd/system/watch-packaged.socket"
must("mv", unit, "/tmp/gone")
must("systemctl", "daemon-reload")
must("systemctl", "start", "watch-packaged.service")
assert must("systemctl", "is-active", "watch-packaged.service") == "active" and not os.path.exists("/run/watch-manager-files/socket")
must("mv", "/tmp/gone", unit)
must("sh", setup, "start")
assert active()
must("systemctl", "reset-failed")
must("systemctl", "restart", "watch-packaged.service")
assert active()
must("systemctl", "stop", "watch-packaged.service")
must("systemctl", "start", "watch-packaged.service")
assert active()
# (not too often in a short time for systemd)
must("systemctl", "reset-failed")
must("systemctl", "stop", "watch-packaged.service", "watch-packaged.socket")
must("systemctl", "start", "sockets.target")
must("systemctl", "start", "watch-packaged.service")
assert active()
bridge_group = pwd.getpwnam("watchman").pw_gid
for path, owner in (("/run/watch-manager/settings", 1000), ("/run/watch-manager-files/socket", 0)):
    s = os.stat(path)
    assert stat.S_ISSOCK(s.st_mode) and stat.S_IMODE(s.st_mode) == 0o660 and s.st_uid == owner and s.st_gid == bridge_group, (path, s)
assert "watchman" not in must("id", "-Gn", "ceres").split() and must("id", "-Gn", "watchman") == "watchman"

# Both services, each with a session
c = Computer()
assert c.greeting == {"bridge": 1, "services": [1, 2]}, c.greeting
for service in (1, 2):
    assert c.ok(service, 1, {"v": 1})["v"] == 1
pages = c.ok(1, 2, {})["pages"]
ids = [p["id"] for p in pages]
assert "units" in ids and "ssh" not in ids, ids
assert c.ok(1, 3, {"key": "units.h12", "value": True})["value"] is True
assert c.ask(1, 3, {"key": "ssh.enabled", "value": False}) == (0xff, {"code": "unknown_key"})
assert "packages" in c.ok(2, 0x20, {})
# It is nothing but this: the user, no right that sudo would need
pid = must("pgrep", "-x", "watch-settings")
status = dict(l.split(":\t") for l in pathlib.Path(f"/proc/{pid}/status").read_text().splitlines() if ":\t" in l)
assert status["Uid"].split()[0] == "1000" and status["NoNewPrivs"] == "1", status
bridge = must("pgrep", "-x", "watch-bridge")
status = dict(l.split(":\t") for l in pathlib.Path(f"/proc/{bridge}/status").read_text().splitlines() if ":\t" in l)
assert int(status["Uid"].split()[0]) == pwd.getpwnam("watchman").pw_uid and status["CapEff"] == "0" * 16 and status["Groups"].split() == [str(bridge_group)], status
# Five at once: the fifth has not all of it
more = [Computer() for _ in range(3)]
for m in more:
    assert m.ok(1, 1, {"v": 1}) and m.ok(2, 1, {"v": 1})
fifth = Computer()
assert fifth.close() != 0
for m in more:
    m.close()
assert c.ok(1, 2, {})["pages"]
c.process.kill()
until(lambda: run("pgrep", "-x", "watch-bridge").returncode and run("pgrep", "-x", "watch-settings").returncode)

# Whatever is asked for, it is the bridge
for command in (["id"], ["/bin/sh", "-c", "touch /tmp/was-here"], ["$(touch /tmp/was-here)"], ["; touch /tmp/was-here"]):
    assert Computer(*command).close() == 0
assert Computer("sftp", options=("-s",)).close() == 0
assert "PTY" in run(*ssh("watchman", options=("-tt",)), input="").stderr and not os.path.exists("/tmp/was-here")
common = ["-F", "/dev/null", "-P", PORT, "-i", "/tmp/keys/computer", "-o", "BatchMode=yes", "-o", "UserKnownHostsFile=/tmp/keys/known"]
for command in (["sftp", *common, "watchman@127.0.0.1"], ["scp", *common, "/etc/hosts", "watchman@127.0.0.1:/tmp/was-here"],
                ["scp", "-O", *common, "/etc/hosts", "watchman@127.0.0.1:/tmp/was-here"]):
    r = run(*command, input="")
    assert r.returncode != 0 and not os.path.exists("/tmp/was-here"), r
until(lambda: run("pgrep", "-x", "watch-settings").returncode)
# No way through it: ports, sockets, agent, a second session
listener = socket.socket()
listener.bind(("127.0.0.1", 0))
listener.listen(5)
port = listener.getsockname()[1]
must("sh", "-c", "eval $(ssh-agent -a /tmp/agent) >/dev/null; SSH_AUTH_SOCK=/tmp/agent ssh-add -q /tmp/keys/other")
for options in (("-L", f"40001:127.0.0.1:{port}"), ("-L", "/tmp/forwarded:/run/dbus/system_bus_socket"), ("-R", f"40001:127.0.0.1:{port}"),
                ("-R", "/tmp/backwards:/tmp/agent"), ("-D", "40001"), ("-A",), ("-X",), ("-w", "0:0")):
    c = Computer(options=options)
    time.sleep(0.3)
    assert c.process.poll() is None, (options, c.process.stderr.read())
    environment = pathlib.Path(f"/proc/{must('pgrep', '-x', 'watch-bridge')}/environ").read_text()
    assert "SSH_AUTH_SOCK" not in environment and "DISPLAY" not in environment, options
    s = socket.socket()
    s.settimeout(3)
    try:
        s.connect(("127.0.0.1", 40001))
        s.sendall(b"x")
        answer = s.recv(1)
    except OSError:
        answer = b""
    listener.settimeout(0.5)
    try:
        listener.accept()
        assert False, (options, "came through")
    except TimeoutError:
        pass
    assert not answer and not os.path.exists("/tmp/backwards"), options
    if os.path.exists("/tmp/forwarded"):
        u = socket.socket(socket.AF_UNIX)
        u.settimeout(3)
        try:
            u.connect("/tmp/forwarded")
            u.sendall(b"\0AUTH\r\n")
            assert not u.recv(1)
        except OSError:
            pass
        os.unlink("/tmp/forwarded")
    c.close()
assert run(*ssh("watchman", options=("-W", f"127.0.0.1:{port}"))).returncode != 0
master = subprocess.Popen(ssh("watchman", options=("-M", "-S", "/tmp/master")), stdin=subprocess.PIPE, stdout=subprocess.DEVNULL)
until(lambda: os.path.exists("/tmp/master"))
until(lambda: run("pgrep", "-x", "watch-bridge").returncode == 0)
r = run(*ssh("watchman", options=("-S", "/tmp/master", "-o", "ControlMaster=no")), input="")
assert len(must("pgrep", "-x", "watch-bridge").split()) == 1, r
master.kill()

# Programs of the user: the settings they have anyway, not the packages
r = subprocess.run(["sudo", "-u", "ceres", "/usr/libexec/watch-bridge"], input=b"", capture_output=True, timeout=20)
assert cbor2.loads(r.stdout[4:4 + struct.unpack("<H", r.stdout[2:4])[0]])["services"] == [1], r
assert run("sudo", "-u", "ceres", "ls", "/run/watch-manager-files").returncode != 0
assert run("sudo", "-u", "ceres", "touch", "/run/watch-manager-files/x").returncode != 0
for user_name in ("nobody",):
    r = subprocess.run(["sudo", "-u", user_name, "/usr/libexec/watch-bridge"], input=b"", capture_output=True, timeout=20)
    assert cbor2.loads(r.stdout[4:4 + struct.unpack("<H", r.stdout[2:4])[0]])["services"] == [], r

# The services come and go
c = Computer()
c.ok(2, 1, {"v": 1})
must("systemctl", "restart", "watch-packaged.service")
assert c.process.wait(20) != 0
c = Computer()
assert c.greeting["services"] == [1, 2] and c.ok(2, 1, {"v": 1})["v"] == 1
c.close()
must(*user, "stop", "watch-settings.socket")
assert Computer().greeting["services"] == [2]
must(*user, "start", "watch-settings.socket")
must("systemctl", "stop", "watch-packaged.socket", "watch-packaged.service")
assert Computer().greeting["services"] == [1]
log = run("journalctl", "-b", "--no-pager").stdout
assert "Sanitizer" not in log and "runtime error" not in log
print("system: ok")

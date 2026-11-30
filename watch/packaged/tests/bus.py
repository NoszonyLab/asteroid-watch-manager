#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The whole thing under systemd, with the opkg of the watch and a BlueZ and a phone made here.
Root in a throwaway container that runs systemd; see system.sh."""
import hashlib, os, pwd, socket, struct, subprocess, sys, time
import cbor2, dbus, dbus.service
from dbus.mainloop.glib import DBusGMainLoop
from gi.repository import GLib
from packages import *

DBusGMainLoop(set_as_default=True)
bus = dbus.SystemBus()
context = GLib.MainContext.default()
MTU = 517
STATE, SOCKET = "/var/lib/watch-packaged", "/run/watch-manager-files/socket"


def wait(what, timeout=30):
    end = time.time() + timeout
    while not what():
        assert time.time() < end, "timeout"
        context.iteration(False)
        time.sleep(0.002)


class Bluez(dbus.service.Object):
    app = None

    def __init__(self, with_adapter=True):
        self.name = dbus.service.BusName("org.bluez", bus, do_not_queue=True)
        self.with_adapter = with_adapter
        super().__init__(bus, "/")
        self.adapter = Adapter(self)

    @dbus.service.method("org.freedesktop.DBus.ObjectManager", out_signature="a{oa{sa{sv}}}")
    def GetManagedObjects(self):
        objects = {"/org/bluez": {"org.bluez.AgentManager1": {}}}
        if self.with_adapter:
            objects["/org/bluez/hci0"] = {"org.bluez.Adapter1": {}, "org.bluez.GattManager1": {}}
        return dbus.Dictionary({dbus.ObjectPath(k): dbus.Dictionary({i: dbus.Dictionary({}, signature="sv") for i in v}, signature="sa{sv}")
                                for k, v in objects.items()}, signature="oa{sa{sv}}")

    @dbus.service.signal("org.freedesktop.DBus.ObjectManager", signature="oa{sa{sv}}")
    def InterfacesAdded(self, path, interfaces):
        pass

    @dbus.service.signal("org.freedesktop.DBus.ObjectManager", signature="oas")
    def InterfacesRemoved(self, path, interfaces):
        pass


class Adapter(dbus.service.Object):
    refuse = False

    def __init__(self, bluez):
        self.bluez = bluez
        super().__init__(bus, "/org/bluez/hci0")

    @dbus.service.method("org.bluez.GattManager1", in_signature="oa{sv}", sender_keyword="sender")
    def RegisterApplication(self, path, options, sender=None):
        if self.refuse:
            raise dbus.DBusException("", name="org.bluez.Error.Failed")
        self.bluez.app = (sender, path)


class Device(dbus.service.Object):
    @dbus.service.signal("org.freedesktop.DBus.Properties", signature="sa{sv}as")
    def PropertiesChanged(self, interface, changed, invalid):
        pass


class Phone:
    """A phone behind BlueZ"""

    def __init__(self, bluez, device="/org/bluez/hci0/dev_A"):
        self.device = device
        self.sender, app = bluez.app
        done = []
        bus.call_async(self.sender, app, "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", "", (), done.append, print)
        wait(lambda: done)
        self.chars = {}
        for path, interfaces in done[0].items():
            for name, p in interfaces.items():
                if name.startswith("org.bluez.Gatt"):
                    self.chars[str(p["UUID"])[4:8]] = (str(path), p)
        assert sorted(self.chars) == ["3001", "3002", "3003", "3071"], self.chars
        assert list(self.chars["3001"][1]["Flags"]) == ["encrypt-authenticated-write"]
        assert list(self.chars["3003"][1]["Flags"]) == ["write-without-response", "encrypt-authenticated-write"]
        assert list(self.chars["3002"][1]["Flags"]) == ["encrypt-authenticated-read", "encrypt-authenticated-notify"]
        assert all(self.chars[c][1]["Service"] == self.chars["3071"][0] for c in ("3001", "3002", "3003"))
        self.inbox, self.part, self.id = [], b"", 0
        bus.add_signal_receiver(self.changed, "PropertiesChanged", "org.freedesktop.DBus.Properties", self.sender, self.chars["3002"][0])
        self.call("3002", "StartNotify", "")

    def call(self, char, method, signature, *args):
        done = []
        bus.call_async(self.sender, self.chars[char][0], "org.bluez.GattCharacteristic1", method, signature, args,
                       lambda *r: done.append(None), lambda e: done.append(e))
        wait(lambda: done)
        return done[0] and done[0].get_dbus_name()

    def changed(self, interface, changed, invalid):
        self.chunk(bytes(changed["Value"]))

    def chunk(self, value):
        if value[0] & 0x80:
            self.part = b""
        self.part += value[1:]
        size, kind, number = struct.unpack("<HBH", self.part[:5])
        if len(self.part) == size + 5:
            self.inbox.append((kind, number, cbor2.loads(self.part[5:])))

    def write(self, char, value, **options):
        o = {"device": dbus.ObjectPath(self.device), "mtu": dbus.UInt16(MTU), "link": "LE", "offset": dbus.UInt16(0)}
        o.update(options)
        return self.call(char, "WriteValue", "aya{sv}", dbus.ByteArray(value), dbus.Dictionary(o, signature="sv"))

    def send(self, kind, body):
        self.id += 1
        body = cbor2.dumps(body)
        message = struct.pack("<HBH", len(body), kind, self.id) + body
        chunks = [message[i:i + 511] for i in range(0, len(message), 511)]
        for i, chunk in enumerate(chunks):
            assert self.write("3001", bytes([(0 if i else 0x80) | i]) + chunk) is None
        return self.id

    def get(self, kind, number=0, timeout=30):
        found = lambda: [m for m in self.inbox if m[0] in (kind, 0xff) and m[1] == number]
        wait(found, timeout)
        m = found()[0]
        self.inbox.remove(m)
        return m[2]

    def ask(self, kind, body, timeout=30):
        return self.get(kind + 0x80, self.send(kind, body), timeout)

    def hello(self):
        return self.ask(1, {"v": 1})

    def data(self, transfer, offset, chunk):
        assert self.write("3003", struct.pack("<II", transfer, offset) + chunk) is None

    def upload(self, kind, content, stop=None):
        begin = self.ask(0x10, {"kind": kind, "name": "x", "size": len(content), "sha256": hashlib.sha256(content).digest()})
        acked = begin["offset"]
        for at in range(begin["offset"], len(content) if stop is None else stop, 504):
            while at + 504 - acked > begin["window"]:
                acked = self.get(0x41)["offset"]
            self.data(begin["transfer"], at, content[at:at + 504])
        self.inbox = [m for m in self.inbox if m[0] != 0x41]
        return begin

    def finish(self, kind, content):
        return self.ask(0x12, {"transfer": self.upload(kind, content)["transfer"]})

    def install(self, path):
        content = open(path, "rb").read()
        r = self.finish("package", content)
        assert r == {}, r
        return self.ask(0x21, {"sha256": hashlib.sha256(content).digest()})

    def result(self, job):
        r = self.get(0x43, timeout=60)
        assert r["job"] == job, r
        assert self.ask(0x23, {"job": job}) == {}
        return r


class Desk(Phone):
    """A computer on the socket"""

    def __init__(self):
        self.socket = socket.socket(socket.AF_UNIX)
        self.socket.connect(SOCKET)
        self.inbox, self.part, self.id, self.bytes, self.closed = [], b"", 0, b"", False

    def packet(self, channel, value, service=2):
        self.socket.sendall(struct.pack("<BBH", service, channel, len(value)) + value)

    def write(self, char, value):
        self.packet({"3001": 1, "3003": 3}[char], value)

    def pump(self):
        try:
            data = self.socket.recv(65536, socket.MSG_DONTWAIT)
            self.closed = self.closed or not data
        except BlockingIOError:
            return
        except ConnectionResetError:
            self.closed = True
            return
        self.bytes += data
        while len(self.bytes) >= 4:
            service, channel, size = struct.unpack("<BBH", self.bytes[:4])
            assert service == 2 and channel == 2 and 1 <= size <= 512
            if len(self.bytes) < 4 + size:
                break
            value, self.bytes = self.bytes[4:4 + size], self.bytes[4 + size:]
            self.chunk(value)

    def get(self, kind, number=0, timeout=30):
        found = lambda: self.pump() or [m for m in self.inbox if m[0] in (kind, 0xff) and m[1] == number]
        wait(found, timeout)
        m = found()[0]
        self.inbox.remove(m)
        return m[2]

    def gone(self):
        wait(lambda: self.pump() or self.closed)
        return True


def systemctl(*args):
    return subprocess.run(["systemctl", *args], stdout=subprocess.PIPE, text=True).stdout.strip()


def restart():
    bluez.app = None
    systemctl("restart", "watch-packaged")
    wait(lambda: bluez.app)
    return Phone(bluez)


def as_user(*command):
    return subprocess.run(["sudo", "-u", "ceres", *command], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True).stdout


setup_opkg()
bluez = Bluez(with_adapter=False)
systemctl("start", "watch-packaged")
assert systemctl("is-active", "watch-packaged") == "active", subprocess.run(["journalctl", "-b", "-u", "watch-packaged"])
# The adapter comes late, as with bluebinder; once it refuses
time.sleep(0.5)
assert bluez.app is None
bluez.with_adapter = True
bluez.InterfacesAdded("/org/bluez/hci0", dbus.Dictionary({"org.bluez.GattManager1": dbus.Dictionary({}, signature="sv")}, signature="sa{sv}"))
wait(lambda: bluez.app)
bluez.app = None
bluez.InterfacesRemoved("/org/bluez/hci0", ["org.bluez.GattManager1"])
bluez.InterfacesAdded("/org/bluez/hci0", dbus.Dictionary({"org.bluez.GattManager1": dbus.Dictionary({}, signature="sv")}, signature="sa{sv}"))
wait(lambda: bluez.app)

phone = Phone(bluez)
hello = phone.hello()
assert hello["v"] == 1 and hello["arch"] == ["all", "noarch", "armv7vehf-neon"] and hello["free"] > 0 and "result" not in hello, hello

# Only BlueZ is listened to
path = phone.chars["3001"][0]
for method, args in (("WriteValue", ["array:byte:128,4,0,1,1,0,161,97,118,1", "dict:string:string:"]), ("StopNotify", []), ("ReadValue", ["dict:string:string:"])):
    out = as_user("dbus-send", "--system", "--print-reply", f"--dest={phone.sender}", path if method == "WriteValue" else phone.chars["3002"][0],
                  f"org.bluez.GattCharacteristic1.{method}", *args)
    assert "AccessDenied" in out or "NotPermitted" in out or "Access" in out, out
out = subprocess.run(["dbus-send", "--system", "--print-reply", f"--dest={phone.sender}", phone.chars["3002"][0], "org.bluez.GattCharacteristic1.StopNotify"],
                     stderr=subprocess.PIPE, text=True).stderr
assert "NotPermitted" in out, out  # root, but not BlueZ
assert phone.ask(0x20, {}) == {"packages": [], "more": False}
# Nor do signals of others count
job = phone.install(make("forged", scripts={"postinst": "sleep 2"}))["job"]
wait(lambda: any(m[0] == 0x42 for m in phone.inbox))
for where, what, *args in (
        ("/org/freedesktop/systemd1", "org.freedesktop.systemd1.Manager.JobRemoved", "uint32:1", "objpath:/x", "string:watch-package-job.service", "string:done"),
        ("/org/freedesktop/DBus", "org.freedesktop.DBus.NameOwnerChanged", "string:org.bluez", "string:", "string::1.9999"),
        ("/", "org.freedesktop.DBus.ObjectManager.InterfacesRemoved", "objpath:/org/bluez/hci0", "array:string:org.bluez.GattManager1"),
        (phone.device, "org.freedesktop.DBus.Properties.PropertiesChanged", "string:org.bluez.Device1", "dict:string:variant:Connected,boolean:false", "array:string:")):
    for i in range(3):
        as_user("dbus-send", "--system", "--type=signal", f"--dest={phone.sender}", where, what, *args)
    as_user("dbus-send", "--system", "--type=signal", where, what, *args)
assert phone.ask(0x20, {})["packages"] == []
r = phone.get(0x43)
assert r["ok"] and r["job"] == job, r
phone.ask(0x23, {"job": job})
phone.ask(0x22, {"name": "forged"})
r = phone.get(0x43)
phone.ask(0x23, {"job": r["job"]})
phone.inbox.clear()
# Values that are refused
assert phone.write("3001", b"\x80", offset=dbus.UInt16(1)) == "org.bluez.Error.InvalidOffset"
assert phone.write("3003", b"x" * 513) == "org.bluez.Error.InvalidValueLength"
assert phone.write("3003", b"x", device=dbus.ObjectPath("/org/bluez/hci0/dev_B")) == "org.bluez.Error.NotPermitted"

# Packages
def ok(reply):
    assert "job" in reply and "code" not in reply, reply
    r = phone.result(reply["job"])
    assert r["ok"], r
    return r

r = ok(phone.install(make("app", size=300000)))
assert r["op"] == "install" and r["version"] == "1.0"
stages = [m[2]["stage"] for m in phone.inbox if m[0] == 0x42]
assert "unpack" in stages and "configure" in stages, stages
assert [m[2]["stage"] for m in phone.inbox if m[0] == 0x42] == sorted(stages, key=["check", "unpack", "configure"].index)
phone.inbox.clear()
packages = phone.ask(0x20, {})["packages"]
assert packages[0]["name"] == "app" and packages[0]["title"] == "The app" and packages[0]["icon"] == "ios-app" and packages[0]["removable"], packages
assert not os.path.exists(STATE + "/job.ipk") and not os.path.exists(STATE + "/data")
ok(phone.install(make("addon", depends="app")))
r = phone.ask(0x22, {"name": "app"})
assert r["code"] == "has_dependants" and r["names"] == ["addon"], r
assert phone.install(make("alien", arch="x86_64"))["code"] == "wrong_arch"
assert phone.install(make("needy", depends="nosuch"))["names"] == ["nosuch"]
ok(phone.ask(0x22, {"name": "addon"}))
assert "addon" not in status()
r = phone.result(phone.install(make("bad", scripts={"postinst": "echo says no; exit 3"}))["job"])
assert not r["ok"] and r["error"]["code"] == "opkg" and r["error"]["exit"] == 255 and "says no" in r["error"]["log"], r
ok(phone.install(make("bad")))

# What a package may do: everything, with the job in a unit of its own
r = ok(phone.install(make("wide", scripts={"postinst": "touch /usr/bin/wide-was-here /home/ceres/wide; id -u > /etc/wide; cat /proc/self/cgroup > /etc/wide.cgroup"})))
assert open("/etc/wide").read() == "0\n" and "watch-package-job" in open("/etc/wide.cgroup").read()
assert os.path.exists("/usr/bin/wide-was-here")

# Wrong checksum, resumed transfer, also over a restart of the daemon
content = os.urandom(200000)
begin = phone.ask(0x10, {"kind": "package", "name": "x", "size": len(content), "sha256": hashlib.sha256(b"else").digest()})
phone.data(begin["transfer"], 0, content[:504])
phone.ask(0x13, {"transfer": begin["transfer"]})
path = make("again", size=200000)
content = open(path, "rb").read()
phone.upload("package", content, stop=504 * 100)
Device(bus, phone.device).PropertiesChanged("org.bluez.Device1", {"Connected": dbus.Boolean(False)}, [])
time.sleep(0.2)
assert phone.ask(0x20, {})["code"] == "hello"
phone.hello()
assert phone.upload("package", content, stop=504 * 200)["offset"] == 504 * 100
phone = restart()
phone.hello()
begin = phone.upload("package", content)
assert begin["offset"] == 504 * 200, begin
assert phone.ask(0x12, {"transfer": begin["transfer"]}) == {}
ok(phone.ask(0x21, {"sha256": hashlib.sha256(content).digest()}))

# The connection breaks while it is installed, and the daemon goes too: the job does not care, the result waits
job = phone.install(make("slow", scripts={"postinst": "sleep 3"}))["job"]
assert phone.ask(0x22, {"name": "app"})["job"]["job"] == job
phone = restart()
assert systemctl("is-active", "watch-package-job") == "activating"
hello = phone.hello()
assert hello["job"]["job"] == job and "result" not in hello, hello
r = phone.get(0x43)
assert r["ok"] and r["job"] == job, r
assert phone.hello()["result"]["job"] == job
phone = restart()
assert phone.hello()["result"]["ok"]
assert phone.ask(0x23, {"job": job}) == {}
assert "result" not in phone.hello()

# A job that is killed is looked into, and the next one works
job = phone.install(make("killed", scripts={"postinst": "sleep 6"}))["job"]
wait(lambda: any(m[0] == 0x42 and m[2]["stage"] == "configure" for m in phone.inbox))
systemctl("kill", "-s", "KILL", "watch-package-job")
r = phone.result(job)
assert r["error"]["code"] == "interrupted", r
phone.inbox.clear()
ok(phone.install(make("killed", version="2")))

# The package is the daemon
files = {}
for file in ("usr/lib/systemd/system/watch-packaged.service", "usr/libexec/watch-packaged", "usr/libexec/watch-package-job", "usr/libexec/watch-wallpaper"):
    with open("/" + file, "rb") as f:
        files[file] = (f.read(), os.stat("/" + file).st_mode & 0o777)
job = phone.install(make("watch-packaged", desktop=False, files=files,
                         scripts={"prerm": "systemctl stop watch-packaged", "postinst": "systemctl daemon-reload; systemctl restart watch-packaged; sleep 1"}))["job"]
bluez.app = None
wait(lambda: bluez.app and "watch-packaged" in status())
time.sleep(1.5)
phone = Phone(bluez)
assert phone.hello()["result"]["ok"]
phone.ask(0x23, {"job": job})

# Wallpapers
picture = b"\xff\xd8\xff" + os.urandom(100000)
r = phone.finish("wallpaper", picture)
name = "phone-" + hashlib.sha256(picture).hexdigest()[:12] + ".jpg"
assert r == {"id": "user/" + name}, (r, subprocess.run(["journalctl", "-b", "-u", "watch-wallpaper", "-n", "20"]))
file = "/home/ceres/.local/share/asteroid-launcher/wallpapers/full/" + name
assert open(file, "rb").read() == picture and os.stat(file).st_uid == pwd.getpwnam("ceres").pw_uid
assert os.listdir(os.path.dirname(file)) == [name]
assert phone.finish("wallpaper", b"<svg/>" * 10)["code"] == "bad_file"
# The user's own links lead nowhere the user cannot write
subprocess.run(["rm", "-rf", os.path.dirname(file)])
os.symlink("/etc", os.path.dirname(file))
before = os.listdir("/etc")
assert phone.finish("wallpaper", b"\xff\xd8\xff" + os.urandom(1000))["code"] == "io"
assert os.listdir("/etc") == before
os.unlink(os.path.dirname(file))

# Computers beside the phone
import stat
s = os.stat(SOCKET)
assert stat.S_IMODE(s.st_mode) == 0o660 and s.st_uid == 0 and s.st_gid == pwd.getpwnam("watchman").pw_gid
def connects(user):
    return subprocess.run(["sudo", "-u", user, "python3", "-c", f"""
import socket; s = socket.socket(socket.AF_UNIX); s.connect("{SOCKET}")
s.sendall(bytes([2, 1, 10, 0, 128, 4, 0, 1, 1, 0, 161, 97, 118, 1])); s.settimeout(3); raise SystemExit(not s.recv(1))"""], stderr=subprocess.DEVNULL).returncode == 0
assert connects("watchman") and connects("root") and not connects("ceres") and not connects("nobody")
# The mode is not the only lock
os.chmod(SOCKET, 0o666)
assert connects("watchman") and not connects("ceres") and not connects("nobody")
os.chmod(SOCKET, 0o660)
desk, other = Desk(), Desk()
assert desk.ask(0x20, {})["code"] == "hello" and desk.hello()["v"] == other.hello()["v"] == 1
content = open(make("desk", size=300000), "rb").read()
time.sleep(10.5)  # the phone was at a file a moment ago
begin = desk.upload("package", content, stop=504 * 200)
assert begin["window"] == 65536 and begin["ack"] == 16384
assert phone.ask(0x10, {"kind": "package", "name": "x", "size": 9, "sha256": bytes(32)})["code"] == "busy"
assert other.ask(0x11, {"transfer": begin["transfer"]})["code"] == "not_found"
# It breaks and goes on in another connection
desk.socket.close()
desk = Desk()
desk.hello()
assert desk.upload("package", content)["offset"] == 504 * 200
begin = desk.ask(0x10, {"kind": "package", "name": "x", "size": len(content), "sha256": hashlib.sha256(content).digest()})
assert desk.ask(0x12, {"transfer": begin["transfer"]}) == {}
job = desk.ask(0x21, {"sha256": hashlib.sha256(content).digest()})["job"]
r = desk.get(0x43)
assert r["ok"] and r["job"] == job, r
assert other.get(0x43) == r and phone.get(0x43) == r
assert desk.ask(0x23, {"job": job}) == {}
assert "result" not in phone.hello()
# Other packets end it
for bad in (b"\x01\x01\x01\x00a", b"\x00\x02\x01\x00a", b"\x02\x02\x01\x00a", b"\x02\x01\x00\x00", b"\x02\x01\x01\x02", b"GET / HTTP/1.1\r\n"):
    d = Desk()
    d.socket.sendall(bad)
    assert d.gone()
# Who asks and does not read is not read either, and costs nobody else
d = Desk()
d.hello()
request = struct.pack("<HBH", 1, 0x20, 1) + b"\xa0"
d.socket.setblocking(False)
sent = 0
try:
    while sent < 20_000_000:
        sent += d.socket.send((struct.pack("<BBH", 2, 1, 7) + b"\x80" + request) * 100)
except BlockingIOError:
    pass
assert sent < 20_000_000
assert desk.ask(0x20, {})["more"] is False and "packages" in phone.ask(0x20, {})
# Nor does who reads, and asks and asks: the others wait for one of its requests, not for all
import statistics, threading
for c in (other, d):
    c.socket.close()
time.sleep(0.3)
flood, going = (struct.pack("<BBH", 2, 1, 7) + b"\x80" + request) * 600, True
def forever(what):
    try:
        while going:
            what()
    except OSError:
        pass
asking = [Desk(), Desk()]
threads = []
for d in asking:
    d.hello()
    d.socket.setblocking(True)
    threads += [threading.Thread(target=forever, args=(what,), daemon=True)
                for what in (lambda d=d: d.socket.recv(65536), lambda d=d: d.socket.sendall(flood))]
for t in threads:
    t.start()
time.sleep(0.5)
newer = Desk()
took = []
for i in range(40):
    for c in (desk, newer, phone):
        start = time.monotonic()
        assert c.hello()["v"] == 1
        took.append(time.monotonic() - start)
assert statistics.median(took) < 0.02, sorted(took)
newer.socket.close()
going = False
for d in asking:
    d.socket.shutdown(socket.SHUT_RDWR)
for t in threads:
    t.join(5)
for d in asking:
    d.socket.close()
# What was asked for is done, also when who asked goes without a word of the answers
for gone in (socket.SHUT_WR, None):
    time.sleep(0.3)
    d = Desk()
    d.hello()
    content = os.urandom(5000)
    begin = d.ask(0x10, {"kind": "package", "name": "x", "size": 5000, "sha256": hashlib.sha256(content).digest()})
    d.data(begin["transfer"], 0, content[:504])
    body = cbor2.dumps({"transfer": begin["transfer"]})
    d.socket.sendall((struct.pack("<BBH", 2, 1, 7) + b"\x80" + request) * 300 + struct.pack("<BBH", 2, 1, 6 + len(body)) + b"\x80" + struct.pack("<HBH", len(body), 0x13, 9) + body)
    d.socket.shutdown(gone) if gone is not None else d.socket.close()
    wait(lambda: (gone is not None and d.pump()) or not os.path.exists(STATE + "/data"), 5)
    if gone is not None:
        assert d.gone()
# No more than four
five = [Desk() for i in range(4)]
assert five[-1].gone()
for d in five + [d]:
    d.socket.close()
time.sleep(0.3)
assert desk.hello()["v"] == 1 and Desk().hello()["v"] == 1

# BlueZ restarts
bluez.app = None
bus.release_name("org.bluez")
time.sleep(0.2)
bus.request_name("org.bluez")
wait(lambda: bluez.app)
phone = Phone(bluez)
phone.hello()

# What the process has
pid = systemctl("show", "-p", "MainPID", "--value", "watch-packaged")
fields = dict(line.split(":\t") for line in open(f"/proc/{pid}/status").read().splitlines() if ":\t" in line)
assert fields["CapEff"] == fields["CapBnd"] == "0" * 16 and fields["NoNewPrivs"] == "1" and fields["Uid"].split()[0] == "0", fields
for path in ("/usr/x", "/etc/x", "/var/lib/opkg/x", "/home/ceres/x"):
    r = subprocess.run(["nsenter", "-t", pid, "-m", "touch", path], stderr=subprocess.DEVNULL)
    assert r.returncode and not os.path.exists(path), path
print("seccomp:", fields["Seccomp"])
rss = fields["VmRSS"]
assert not [l for l in subprocess.run(["journalctl", "-b", "-u", "watch-packaged"], stdout=subprocess.PIPE, text=True).stdout.splitlines()
            if "Sanitizer" in l or "SIGSYS" in l or "runtime error" in l]
print("bus: ok, RSS", rss)

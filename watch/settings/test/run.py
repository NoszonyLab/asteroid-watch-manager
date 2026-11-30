#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A phone against asteroid-btsyncd, and a computer against watch-settings beside it: run.py <asteroid-btsyncd> <vectors.json> [name of a test …]"""
import datetime
import json
import os
import pathlib
import random
import re
import socket
import struct
import subprocess
import sys
import tempfile
import time
import traceback

import cbor2
import dbus
import dbus.mainloop.glib
from gi.repository import GLib

import stubs

HELLO, SCHEMA, SET, ITEMS, PREVIEW, CHANGED, ERROR = 1, 2, 3, 4, 5, 0x40, 0xFF
REQUEST, RESPONSE = "00002001-0000-0000-0000-00a57e401d05", "00002002-0000-0000-0000-00a57e401d05"
STOCK = pathlib.Path("/usr/share/asteroid-launcher")

tmp = pathlib.Path(tempfile.mkdtemp())
os.environ.update(HOME=str(tmp), XDG_CONFIG_HOME=str(tmp / "config"), XDG_DATA_HOME=str(tmp / "data"), XDG_CACHE_HOME=str(tmp / "cache"),
                  XDG_RUNTIME_DIR=str(tmp / "run"), LANG="C.UTF-8", ASAN_OPTIONS="detect_leaks=0:halt_on_error=1",
                  UBSAN_OPTIONS="print_stacktrace=1")
(tmp / "run").mkdir(mode=0o700)
USER = tmp / "data/asteroid-launcher"


def start_bus():
    process = subprocess.Popen(["dbus-daemon", "--session", "--nofork", "--print-address=1"], stdout=subprocess.PIPE, text=True)
    return process.stdout.readline().strip()


os.environ["DBUS_SYSTEM_BUS_ADDRESS"] = start_bus()
os.environ["DBUS_SESSION_BUS_ADDRESS"] = start_bus()
os.environ.pop("PULSE_DBUS_SERVER", None)
os.environ["TZ"] = "XYZ-2"
time.tzset()
dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
system = dbus.SystemBus()
context = GLib.MainContext.default()


def until(condition, timeout=10.0):
    end = time.monotonic() + timeout
    tick = GLib.timeout_add(20, lambda: True)
    try:
        while not condition():
            if time.monotonic() > end:
                return False
            context.iteration(True)
        return True
    finally:
        GLib.source_remove(tick)


def settle(seconds):
    until(lambda: False, seconds)


def files():
    for path, text in {"watchfaces/000-default-digital.qml": "", "watchfaces/002-analog-70s-classic.qml": "",
                       "watchfaces/005-analog-circle-shades.qml": "", "watchfaces/weathericons.js": "",
                       "applauncher/000-default-horizontal.qml": "", "applauncher/003-turbo-list.qml": "",
                       "wallpapers/full/000-flatmesh.qml": "", "wallpapers/full/000-flatmesh.jpg": "x" * 100,
                       "wallpapers/full/011-egil-sjøholt.jpg": "y" * 70000, "wallpapers/227/011-egil-sjøholt.jpg": "thumb",
                       "wallpapers/140/011-egil-sjøholt.jpg": "far"}.items():
        (STOCK / path).parent.mkdir(parents=True, exist_ok=True)
        (STOCK / path).write_text(text)
    (STOCK / "watchfaces-preview").mkdir(exist_ok=True)
    (STOCK / "watchfaces-preview/000-default-digital-full.webp").write_bytes(bytes(range(256)) * 100)
    (STOCK / "watchfaces-preview/005-analog-circle-shades-full.webp").write_bytes(b"z" * 59001)
    for name in "watchfaces", "wallpapers/full":
        (USER / name).mkdir(parents=True, exist_ok=True)
    (USER / "watchfaces/my-face.qml").write_text("")
    (USER / "watchfaces/000-default-digital.qml").write_text("")
    for i in range(120):
        (USER / f"wallpapers/full/phone-{i:03}.jpg").write_bytes(b"p" * (60000 if i == 1 else 50))
    pathlib.Path("/etc/asteroid/machine.conf").write_text(
        "[Display]\nROUND=true\n[Capabilities]\nHAS_WLAN=true\nHAS_SPEAKER=true\n[Identity]\nMACHINE=fresh\n")
    for code, name in (("pl", "Polski"), ("en_GB", "English"), ("pt_BR", "Português (Brasileiro)"), ("pt", "Português")):
        pathlib.Path(f"/usr/share/supported-languages/{code}.conf").write_text(f"Name={name}\nLocaleCode={code}.utf8\n")


class Watch:
    """The stubs; those in without are left out"""

    def __init__(self, without=()):
        self.buses = []

        def bus(address="DBUS_SYSTEM_BUS_ADDRESS"):
            new = dbus.bus.BusConnection(os.environ[address])
            new.set_exit_on_disconnect(False)
            self.buses.append(new)
            return new

        def make(name, kind):
            return None if name in without else kind(bus())
        bluez = bus()
        self.bluez = stubs.BluezRoot(bluez)
        self.adapter = stubs.BluezAdapter(bluez)
        self.devices = {path: stubs.Device(bluez, None, path, Connected=True) for path in (stubs.DEVICE, stubs.OTHER)}
        self.mce = make("mce", stubs.Mce)
        self.timedate = make("timedate", stubs.Timedate)
        self.locale = make("locale", stubs.Locale)
        self.lipstick = make("lipstick", stubs.Lipstick)
        self.login = make("login", stubs.Login)
        self.usb = make("usb", stubs.Usb)
        self.ssh = make("ssh", stubs.Ssh)
        self.notifications = stubs.Notifications(bus("DBUS_SESSION_BUS_ADDRESS"))
        self.connman = make("connman", stubs.Connman)
        self.systemd = stubs.Systemd(bus("DBUS_SESSION_BUS_ADDRESS"))
        self.pulse = None
        if "pulse" not in without:
            self.pulse = stubs.PulseServer(f"unix:path={tmp}/pulse-{id(self)}")
            self.lookup = stubs.PulseLookup(bus("DBUS_SESSION_BUS_ADDRESS"), f"unix:path={tmp}/pulse-{id(self)}")

    def close(self):
        if self.pulse:
            self.pulse.server.disconnect()
        for bus in self.buses:
            bus.close()


class Phone:
    def __init__(self, watch, binary):
        self.watch, self.binary = watch, binary
        self.next = 0
        self.device, self.mtu = stubs.DEVICE, 517
        self.messages, self.chunks = [], []
        self.data, self.count = b"", 0
        self.run()

    def run(self):
        self.log = open(tmp / "btsyncd.log", "ab")
        self.process = subprocess.Popen([self.binary], stdout=self.log, stderr=self.log)
        self.watch.adapter.application = None
        assert until(lambda: self.watch.adapter.application), "no RegisterApplication"
        sender, path = self.watch.adapter.application
        objects = []
        system.get_object(sender, path, introspect=False).GetManagedObjects(
            dbus_interface="org.freedesktop.DBus.ObjectManager", reply_handler=objects.append, error_handler=objects.append)
        assert until(lambda: objects)
        self.sender, self.objects = sender, objects[0]
        self.paths = {}
        for p, interfaces in self.objects.items():
            if "org.bluez.GattCharacteristic1" in interfaces:
                self.paths[str(interfaces["org.bluez.GattCharacteristic1"]["UUID"]).lower()] = p
        system.add_signal_receiver(self.notified, "PropertiesChanged", stubs.PROPERTIES, sender, self.paths[RESPONSE])

    def notified(self, interface, changed, invalidated):
        if "Value" not in changed:
            return
        chunk = bytes(changed["Value"])
        self.chunks.append(chunk)
        assert 2 <= len(chunk) <= min(self.mtu - 3, 512), len(chunk)
        if chunk[0] & 0x80:
            assert chunk[0] == 0x80
            self.data, self.count = b"", 0
        assert chunk[0] & 0x7F == self.count, "chunk number"
        self.count = (self.count + 1) % 128
        self.data += chunk[1:]
        size = int.from_bytes(self.data[:2], "little")
        assert len(self.data) <= 5 + size
        if len(self.data) == 5 + size:
            body = cbor2.loads(self.data[5:])
            assert cbor2.dumps(body) == self.data[5:] , "not the shortest form"
            self.messages.append((self.data[2], int.from_bytes(self.data[3:5], "little"), body))

    def write(self, value, device=None, **options):
        """The name of the D-Bus error, or None"""
        done = []
        given = {"device": dbus.ObjectPath(device or self.device), "mtu": dbus.UInt16(self.mtu), "link": "LE", "type": "request", **options}
        system.get_object(self.sender, self.paths[REQUEST], introspect=False).WriteValue(
            dbus.Array(value, signature="y"), dbus.Dictionary(given, signature="sv"), dbus_interface="org.bluez.GattCharacteristic1",
            reply_handler=lambda: done.append(None), error_handler=lambda e: done.append(e.get_dbus_name()))
        assert until(lambda: done), "WriteValue did not return"
        return done[0]

    def notify(self, on):
        done = []
        method = "StartNotify" if on else "StopNotify"
        getattr(system.get_object(self.sender, self.paths[RESPONSE], introspect=False), method)(
            dbus_interface="org.bluez.GattCharacteristic1", reply_handler=lambda: done.append(1), error_handler=done.append)
        assert until(lambda: done)

    def leave(self):
        self.notify(False)

    def send(self, kind, body, raw=None, ident=None):
        if ident is None:
            self.next = self.next % 65535 + 1
            ident = self.next
        data = cbor2.dumps(body) if raw is None else raw
        data = len(data).to_bytes(2, "little") + bytes([kind]) + ident.to_bytes(2, "little") + data
        room = min(self.mtu - 3, 512) - 1
        for i in range(0, len(data), room):
            assert self.write(bytes([(0x80 if i == 0 else 0) | i // room % 128]) + data[i:i + room]) is None
        return ident

    def answer(self, ident, timeout=10.0):
        found = []

        def look():
            found[:] = [m for m in self.messages if m[1] == ident]
            return found
        assert until(look, timeout), f"no answer to {ident}"
        self.messages.remove(found[0])
        return found[0][0], found[0][2]

    def ask(self, kind, body, timeout=10.0):
        got, answer = self.answer(self.send(kind, body), timeout)
        assert got in (kind | 0x80, ERROR)
        return answer if got != ERROR else Failure(answer)

    def hello(self):
        assert self.ask(HELLO, {"v": 1}) == {"v": 1}

    def schema(self):
        pages = self.ask(SCHEMA, {})["pages"]
        self.fields = {f["key"]: f for p in pages for f in p["fields"]}
        return pages

    def set(self, key, value, timeout=10.0):
        return self.ask(SET, {"key": key, "value": value}, timeout)

    def events(self, seconds=0.0):
        if seconds:
            settle(seconds)
        events = [m[2] for m in self.messages if m[0] == CHANGED]
        self.messages = [m for m in self.messages if m[0] != CHANGED]
        return events

    def changed(self, key, value, timeout=5.0):
        return until(lambda: any(m[0] == CHANGED and m[2] == {"key": key, "value": value} for m in self.messages), timeout)

    def stop(self):
        code = self.process.poll()
        self.process.terminate()
        self.process.wait(20)
        return code


class Desk(Phone):
    """A computer, with a process of its own as systemd starts it"""

    def run(self):
        self.mtu = 515
        self.log = open(tmp / "btsyncd.log", "ab")
        self.socket, theirs = socket.socketpair()
        self.process = subprocess.Popen([self.binary], stdin=theirs, stdout=self.log, stderr=self.log)
        theirs.close()
        self.bytes, self.closed = b"", False
        self.socket.setblocking(False)
        self.source = GLib.io_add_watch(self.socket.fileno(), GLib.PRIORITY_DEFAULT, GLib.IOCondition.IN | GLib.IOCondition.HUP, self.readable)

    def readable(self, fd, condition):
        try:
            data = self.socket.recv(65536)
        except ConnectionResetError:
            data = b""
        self.closed = self.closed or not data
        self.bytes += data
        while len(self.bytes) >= 4:
            service, channel, size = struct.unpack("<BBH", self.bytes[:4])
            assert (service, channel) == (1, 2) and 1 <= size <= 512
            if len(self.bytes) < 4 + size:
                break
            value, self.bytes = self.bytes[4:4 + size], self.bytes[4 + size:]
            self.notified(None, {"Value": value}, [])
        return not self.closed

    def packets(self, data):
        sent = 0

        def more():
            nonlocal sent
            try:
                sent += self.socket.send(data[sent:])
            except BlockingIOError:
                pass
            return sent == len(data)
        assert until(more, 30)

    def write(self, value, device=None, **options):
        if value[:512]:
            self.packets(struct.pack("<BBH", 1, 1, len(value[:512])) + value[:512])

    def leave(self):
        if not self.closed:
            GLib.source_remove(self.source)
        self.closed = True
        self.socket.close()

    def stop(self):
        code = super().stop()
        left, self.closed = self.closed, self.closed or not GLib.source_remove(self.source)
        self.socket.close()
        return None if left else code


class Failure(dict):
    @property
    def code(self):
        return self["code"]


def failed(answer, code):
    assert isinstance(answer, Failure) and answer.code == code, f"{answer}, not {code}"
    return True


def dconf(*args):
    """Without blocking the loop the daemons run on"""
    out = subprocess.run(["dconf", *args], capture_output=True, text=True, timeout=10)
    assert out.returncode == 0, out.stderr
    return out.stdout.strip()


def kept(path, check):
    """The daemon writes to dconf without waiting for its service"""
    return until(lambda: check(dconf("read", path)) if callable(check) else dconf("read", path) == check, 3)


DISPLAY = "/system/osso/dsm/display/"
QUICK = "/desktop/asteroid/quickpanel/"
NIGHT = "/desktop/asteroid/nightstand/"
TOGGLES = ("lockButton settingsButton brightnessToggle bluetoothToggle hapticsToggle wifiToggle soundToggle cinemaToggle aodToggle "
           "powerOffToggle rebootToggle musicButton flashlightButton").split()


def test_flags(watch, phone):
    """Nothing is open to a device that is not paired"""
    found = 0
    for path, interfaces in phone.objects.items():
        c = interfaces.get("org.bluez.GattCharacteristic1")
        if c and str(c["UUID"]).lower() in (REQUEST, RESPONSE):
            found += 1
            assert c["Flags"] and all(f.startswith("encrypt-authenticated-") for f in c["Flags"]), c["Flags"]
            assert str(phone.objects[c["Service"]]["org.bluez.GattService1"]["UUID"]).lower().startswith("00002071")
    assert found == 2
    assert [str(f) for f in phone.objects[phone.paths[REQUEST]]["org.bluez.GattCharacteristic1"]["Flags"]] == ["encrypt-authenticated-write"]
    uuids = [str(i["org.bluez.GattCharacteristic1"]["UUID"]).lower() for i in phone.objects.values() if "org.bluez.GattCharacteristic1" in i]
    assert len(uuids) == len(set(uuids))


def test_hello(watch, phone):
    for kind in (SCHEMA, SET, ITEMS, PREVIEW, 0x3F):
        failed(phone.ask(kind, {}), "hello")
    failed(phone.ask(HELLO, {}), "bad_request")
    failed(phone.ask(HELLO, {"v": "1"}), "bad_request")
    failed(phone.ask(HELLO, {"v": 0}), "version")
    assert phone.ask(HELLO, {"v": 7, "new": [1, {"x": None}]}) == {"v": 1}
    failed(phone.ask(0x3F, {}), "unknown_type")
    failed(phone.ask(SET, {}), "bad_request")
    failed(phone.ask(SET, {"key": "display.aod"}), "bad_request")
    kind, body = phone.answer(phone.send(SCHEMA, None, raw=b"\xff"))
    assert kind == ERROR and body["code"] == "bad_request"
    kind, body = phone.answer(phone.send(SCHEMA, None, raw=b""))
    assert kind == ERROR and body["code"] == "bad_request"
    # Not a request, and no id
    for kind, ident in ((0x81, 5), (CHANGED, 6), (ERROR, 7), (0, 8), (HELLO, 0)):
        phone.send(kind, {"v": 1}, ident=ident)
    phone.events(0.5)
    assert not phone.messages, phone.messages


def test_schema(watch, phone):
    phone.hello()
    pages = phone.schema()
    assert [p["id"] for p in pages] == ("display nightstand quickpanel sound wallpaper face launcher time date units language timezone "
                                        "bluetooth wifi usb ssh power about").split()
    for field in phone.fields.values():
        for key in field:
            assert key in "key type label value def ro avail if confirm min max step unit options list args".split(), field
        kind, value = field["type"], field["value"]
        if kind == "bool":
            assert isinstance(value, bool), field
        elif kind == "int":
            assert field["min"] <= value <= field["max"] and field["step"] > 0 and "unit" in field
        elif kind == "enum":
            assert value in [o["id"] for o in field["options"]], field
        elif kind == "order":
            assert len(set(value)) == len(value) <= field["max"] and set(value) <= {o["id"] for o in field["options"]}
        elif kind == "item":
            assert isinstance(value, str) and field["list"] in ("faces", "wallpapers", "zones"), field
        elif kind == "text":
            assert isinstance(value, str) and field["ro"] and (value or field["key"] in ("wifi.network", "ssh.address")), field
        else:
            assert kind == "action" and value is None and isinstance(field["args"], list), field
        if "if" in field:
            assert phone.fields[field["if"]]["type"] == "bool"
    f = phone.fields
    assert f["display.brightness"]["value"] == 60 and f["display.auto_brightness"]["value"] is True
    assert f["display.burn_in"]["value"] == "high" and f["display.tilt_to_wake"]["value"] is False and f["display.tap_to_wake"]["value"] is True
    assert f["nightstand.brightness"]["value"] == 30 and f["nightstand.delay"]["value"] == 5
    assert f["nightstand.face"]["value"] == "002-analog-70s-classic" and f["face.current"]["value"] == "000-default-digital"
    assert f["wallpaper.current"]["value"] == "system/000-flatmesh.jpg" and f["launcher.layout"]["value"] == "000-default-horizontal"
    assert f["quickpanel.fixed"]["value"] == TOGGLES[:2] and f["quickpanel.slider"]["value"] == TOGGLES[2:]
    assert {t: f["quickpanel.on." + t]["value"] for t in TOGGLES} == {t: t not in TOGGLES[-2:] for t in TOGGLES}
    assert f["sound.mute"]["value"] is True and f["sound.volume"]["value"] == 80  # as on the watch, before anything was set
    assert f["language.locale"]["value"] == "pl.utf8" and f["timezone.name"]["value"] == "Europe/Warsaw"
    assert f["usb.mode"]["value"] == "developer_mode" and [o["id"] for o in f["usb.mode"]["options"]] == ["charging_only", "developer_mode", "adb_mode"]
    assert f["wifi.powered"]["value"] is True and f["bluetooth.powered"]["value"] is True and f["bluetooth.connected"]["value"] is True
    assert f["about.codename"]["value"] == "fresh" and all(f["power." + x]["confirm"] for x in ("off", "reboot", "bootloader"))
    for page in pages:
        assert all(k["key"].startswith(page["id"] + ".") for k in page["fields"])
    # Every key of protocol.md, and no other; what the container does not have is left out
    text = (pathlib.Path(sys.argv[2]).parents[2] / "docs/protocol.md").read_text().split("### Keys")[1].split("\n## ")[0]
    keys = {k for k in re.findall(r"`([a-z]+\.[a-z_0-9]+)`", text)} | {"quickpanel.on." + t for t in TOGGLES}
    assert set(f) <= keys and keys - set(f) <= {"about.serial", "about.screen", "about.build"}, (set(f) ^ keys)


def test_small_mtu(watch, phone):
    phone.mtu = 23
    phone.hello()
    phone.schema()
    assert len(phone.fields) > 60
    assert phone.set("units.h12", True) == {"key": "units.h12", "value": True}
    assert kept("/org/asteroidos/settings/use-12h-format", "true")


def other_value(field):
    kind, value = field["type"], field["value"]
    if kind == "bool":
        return not value
    if kind == "int":
        return field["min"] if value != field["min"] else field["min"] + field["step"]
    if kind == "enum":
        return next(o["id"] for o in field["options"] if o["id"] != value)


def test_every_field_is_kept(watch, phone):
    """SET of everything that can be set, SCHEMA after it and in a new session, and back"""
    phone.hello()
    phone.schema()
    before = {k: f for k, f in phone.fields.items() if f["type"] in ("bool", "int", "enum", "item", "order") and not f.get("ro")}
    assert len(before) > 35
    for key, field in before.items():
        if key == "wifi.powered":
            continue
        value = other_value(field)
        if field["type"] == "item":
            value = next(i["id"] for i in phone.ask(ITEMS, {"list": field["list"]})["items"] if i["id"] != field["value"])
        elif field["type"] == "order":
            value = field["value"][::-1]
        answer = phone.set(key, value)
        # The last ones of a row stay on
        if key.startswith("quickpanel.on.") and isinstance(answer, Failure):
            failed(answer, "failed")
            value = field["value"]
        else:
            assert answer == {"key": key, "value": value}, (key, value, answer)
        phone.schema()
        assert phone.fields[key]["value"] == value, (key, phone.fields[key])
    kept = {k: phone.fields[k]["value"] for k in before}
    phone.hello()
    phone.schema()
    for key in before:
        if key != "language.locale":  # the launcher changes the environment, the stub does not
            assert phone.fields[key]["value"] == kept[key], key


def test_dconf_out(watch, phone):
    """What the launcher and asteroid-settings read"""
    phone.hello()
    phone.schema()
    share = "file:///usr/share/asteroid-launcher/"
    cases = [
        ("display.aod", False, "/org/asteroidos/settings/always-on-display", "false"),
        ("display.burn_in", "medium", "/org/asteroidos/settings/burn-in-protection-level", "0.5"),
        ("display.burn_in", "low", "/org/asteroidos/settings/burn-in-protection-level", "0.25"),
        ("display.burn_in", "off", "/org/asteroidos/settings/burn-in-protection-level", "0.0"),
        ("display.burn_in", "high", "/org/asteroidos/settings/burn-in-protection-level", "1.0"),
        ("nightstand.enabled", False, NIGHT + "enabled", "false"),
        ("nightstand.aod", False, NIGHT + "always-on-display", "false"),
        ("nightstand.brightness", 100, NIGHT + "brightness", "100"),
        ("nightstand.delay", 30, NIGHT + "delay", "30"),
        ("nightstand.custom_face", True, NIGHT + "use-custom-watchface", "true"),
        ("nightstand.face", "my-face", NIGHT + "watchface", f"'file://{USER}/watchfaces/my-face.qml'"),
        ("units.h12", True, "/org/asteroidos/settings/use-12h-format", "true"),
        ("units.fahrenheit", True, "/org/asteroidos/settings/use-fahrenheit", "true"),
        # The stock one of two with the same name, as on the watch
        ("face.current", "000-default-digital", "/desktop/asteroid/watchface", f"'{share}watchfaces/000-default-digital.qml'"),
        ("wallpaper.current", "system/000-flatmesh.jpg", "/desktop/asteroid/background-filename", f"'{share}wallpapers/full/000-flatmesh.qml'"),
        ("wallpaper.current", "system/011-egil-sjøholt.jpg", "/desktop/asteroid/background-filename",
         f"'{share}wallpapers/full/011-egil-sjøholt.jpg'"),
        ("wallpaper.current", "user/phone-000.jpg", "/desktop/asteroid/background-filename", f"'file://{USER}/wallpapers/full/phone-000.jpg'"),
        ("launcher.layout", "003-turbo-list", "/desktop/asteroid/applauncher", f"'{share}applauncher/003-turbo-list.qml'"),
    ]
    for key, value, path, text in cases:
        assert phone.set(key, value) == {"key": key, "value": value}, key
        assert kept(path, text), (key, dconf("read", path))
    phone.set("quickpanel.on.musicButton", True)
    phone.set("quickpanel.battery_colored", True)
    phone.set("quickpanel.particles", "logos")
    assert kept(QUICK + "options", lambda text: "logos" in text)
    enabled, options = dconf("read", QUICK + "enabled"), dconf("read", QUICK + "options")
    assert "'musicButton': <true>" in enabled and "'flashlightButton': <false>" in enabled and "'lockButton': <true>" in enabled
    assert "'batteryColored': <true>" in options and "'batteryBottom': <true>" in options and "'particleDesign': <'logos'>" in options


def test_dconf_in(watch, phone):
    """What was changed on the watch"""
    phone.hello()
    phone.schema()
    share = "file:///usr/share/asteroid-launcher/"
    cases = [
        ("/org/asteroidos/settings/always-on-display", "false", "display.aod", False),
        ("/org/asteroidos/settings/burn-in-protection-level", "0.25", "display.burn_in", "low"),
        ("/org/asteroidos/settings/burn-in-protection-level", "1", "display.burn_in", "high"),
        (NIGHT + "enabled", "false", "nightstand.enabled", False),
        (NIGHT + "always-on-display", "false", "nightstand.aod", False),
        (NIGHT + "brightness", "70", "nightstand.brightness", 70),
        (NIGHT + "delay", "10.0", "nightstand.delay", 10),
        (NIGHT + "use-custom-watchface", "true", "nightstand.custom_face", True),
        (NIGHT + "watchface", f"'{share}watchfaces/000-default-digital.qml'", "nightstand.face", "000-default-digital"),
        ("/org/asteroidos/settings/use-12h-format", "true", "units.h12", True),
        ("/org/asteroidos/settings/use-fahrenheit", "true", "units.fahrenheit", True),
        ("/desktop/asteroid/watchface", f"'file://{USER}/watchfaces/my-face.qml'", "face.current", "my-face"),
        ("/desktop/asteroid/watchface", "'file:///gone.qml'", "face.current", None),
        ("/desktop/asteroid/background-filename", f"'{share}wallpapers/full/011-egil-sj%C3%B8holt.jpg'", "wallpaper.current",
         "system/011-egil-sjøholt.jpg"),
        ("/desktop/asteroid/applauncher", f"'{share}applauncher/003-turbo-list.qml'", "launcher.layout", "003-turbo-list"),
        (QUICK + "enabled", "{'lockButton': <false>, 'musicButton': <true>}", "quickpanel.on.lockButton", False),
        (QUICK + "options", "{'particleDesign': <'bubbles'>, 'batteryBottom': <false>}", "quickpanel.particles", "bubbles"),
        # As QML writes it, and with one toggle twice
        (QUICK + "slider", "[<'musicButton'>, <'lockButton'>, <'aodToggle'>, <'musicButton'>, <'nothing'>]", "quickpanel.slider",
         ["musicButton", "aodToggle"]),
        (QUICK + "fixed", "['musicButton', 'settingsButton']", "quickpanel.fixed", ["musicButton", "settingsButton"]),
    ]
    for path, text, key, value in cases:
        dconf("write", path, text)
        assert phone.changed(key, value), (key, value, phone.messages)
        phone.schema()
        assert phone.fields[key]["value"] == value, key
    phone.events()
    dconf("write", NIGHT + "enabled", "false")
    assert phone.events(0.6) == []
    # Many changes of one key are few events
    for i in range(30):
        dconf("write", NIGHT + "brightness", str(i % 2 * 10))
    dconf("write", NIGHT + "brightness", "90")
    assert phone.changed("nightstand.brightness", 90)
    assert len(phone.events(0.5)) < 15
    # A value of a type nobody expects
    dconf("write", NIGHT + "brightness", "['x']")
    dconf("write", QUICK + "enabled", "'x'")
    dconf("write", QUICK + "fixed", "5")
    settle(0.5)
    phone.schema()
    assert phone.fields["nightstand.brightness"]["value"] == 30


def test_quick_panel(watch, phone):
    phone.hello()
    phone.schema()
    f = "quickpanel.fixed"
    assert phone.set(f, ["musicButton", "lockButton"])["value"] == ["musicButton", "lockButton"]
    phone.schema()
    assert phone.fields["quickpanel.slider"]["value"] == TOGGLES[2:11] + ["flashlightButton", "settingsButton"]
    for bad in (["lockButton"], ["lockButton"] * 2, ["lockButton", "nothing"], [], TOGGLES[:3], "lockButton", ["lockButton", 1], None):
        failed(phone.set(f, bad), "bad_value")
    # What is left out or in the fixed row stays in exactly one row
    answer = phone.set("quickpanel.slider", ["wifiToggle", "lockButton", "aodToggle"])
    assert answer["value"][:2] == ["wifiToggle", "aodToggle"] and sorted(answer["value"]) == sorted(set(TOGGLES) - {"musicButton", "lockButton"})
    assert kept(QUICK + "fixed", "[<'musicButton'>, <'lockButton'>]")
    # One of the fixed row and two of the sliding one stay on
    for t in TOGGLES:
        phone.set("quickpanel.on." + t, True)
    assert not isinstance(phone.set("quickpanel.on.musicButton", False), Failure)
    failed(phone.set("quickpanel.on.lockButton", False), "failed")
    off = [phone.set("quickpanel.on." + t, False) for t in TOGGLES if t not in ("musicButton", "lockButton")]
    assert sum(isinstance(a, Failure) for a in off) == 2


def test_no_speaker(watch, phone):
    pathlib.Path("/etc/asteroid/machine.conf").write_text("[Display]\nNEEDS_BURN_IN_PROTECTION=false\n")
    phone.stop()
    phone.run()
    phone.hello()
    phone.schema()
    assert "quickpanel.on.wifiToggle" not in phone.fields and "quickpanel.on.soundToggle" not in phone.fields
    assert "wifiToggle" not in [o["id"] for o in phone.fields["quickpanel.slider"]["options"]]
    assert not {"display.burn_in", "sound.volume", "sound.mute"} & set(phone.fields)
    assert not any(k.startswith("wifi.") for k in phone.fields)
    failed(phone.set("display.burn_in", "off"), "unavailable")
    failed(phone.set("wifi.powered", False), "unavailable")
    failed(phone.set("quickpanel.on.wifiToggle", True), "unavailable")
    # Kept for the watch all the same
    phone.set("quickpanel.slider", phone.fields["quickpanel.slider"]["value"][::-1])
    assert kept(QUICK + "slider", lambda text: "wifiToggle" in text)


def test_mce(watch, phone):
    phone.hello()
    phone.schema()
    cases = [("display.brightness", 100, DISPLAY + "display_brightness", 100), ("display.auto_brightness", False, DISPLAY + "als_enabled", False),
             ("display.tilt_to_wake", True, DISPLAY + "wrist_sensor_enabled", True),
             ("display.tap_to_wake", False, "/system/osso/dsm/powerkey/actions_gesture4", ""),
             ("display.tap_to_wake", True, "/system/osso/dsm/powerkey/actions_gesture4", "unblank")]
    for key, value, config, stored in cases:
        assert phone.set(key, value) == {"key": key, "value": value}
        assert watch.mce.config[config] == stored
    for bad in (5, 0, 101, 55, -10, 2 ** 40, "60", True, None, [60]):
        failed(phone.set("display.brightness", bad), "bad_value")
    for bad in (1, "true", None, [], {}):
        failed(phone.set("display.auto_brightness", bad), "bad_value")
    phone.events(0.5)
    for config, value, key, seen in ((DISPLAY + "display_brightness", dbus.Int32(30), "display.brightness", 30),
                                     (DISPLAY + "als_enabled", dbus.Boolean(True), "display.auto_brightness", True),
                                     (DISPLAY + "wrist_sensor_enabled", dbus.Boolean(False), "display.tilt_to_wake", False),
                                     ("/system/osso/dsm/powerkey/actions_gesture4", dbus.String(""), "display.tap_to_wake", False)):
        watch.mce.outside(config, value)
        assert phone.changed(key, seen), key
    watch.mce.fail["set_config"] = "org.freedesktop.DBus.Error.AccessDenied"
    failed(phone.set("display.brightness", 50), "failed")
    assert phone.schema() and phone.fields["display.brightness"]["value"] == 30


def test_always_on(watch, phone):
    phone.hello()
    phone.schema()
    low = DISPLAY + "use_low_power_mode"

    def check(charger, night, key, follows):
        watch.mce.charger = charger
        phone.set("nightstand.enabled", night)
        phone.set(key, False)
        watch.mce.config[low] = dbus.Boolean(False)
        phone.set(key, True)
        assert bool(watch.mce.config[low]) is follows, (charger, night, key)
    for night in (True, False):
        check("none", night, "display.aod", True)
        check("none", night, "nightstand.aod", False)
    check("wireless", True, "display.aod", False)
    check("wireless", True, "nightstand.aod", True)
    check("usb", False, "display.aod", True)
    check("usb", False, "nightstand.aod", False)


def test_volume(watch, phone):
    pulse = watch.pulse.pulse
    phone.hello()
    phone.schema()
    level = "/desktop/asteroid/pre-mute-level"
    assert phone.set("sound.volume", 30)["value"] == 30 and pulse.step == 3 and kept(level, "0")
    phone.events(0.5)
    phone.schema()
    assert phone.fields["sound.mute"]["value"] is False
    assert phone.set("sound.mute", True)["value"] is True and pulse.step == 0 and kept(level, "30")
    phone.schema()
    assert phone.fields["sound.volume"]["value"] == 30
    assert phone.set("sound.mute", True)["value"] is True and kept(level, "30")
    assert phone.set("sound.mute", False)["value"] is False and pulse.step == 3 and kept(level, "0")
    pulse.outside(10)
    assert phone.changed("sound.volume", 100)
    assert phone.set("sound.volume", 0)["value"] == 0 and phone.set("sound.mute", True)["value"] is True
    assert phone.set("sound.mute", False)["value"] is False and pulse.step == 10
    failed(phone.set("sound.volume", 33), "bad_value")


def test_time(watch, phone):
    phone.hello()
    phone.schema()
    assert phone.set("timezone.name", "America/Argentina/Buenos_Aires")["value"] == "America/Argentina/Buenos_Aires"
    assert watch.timedate.calls[-1] == ("SetTimezone", "America/Argentina/Buenos_Aires", False)
    for bad in ("CET", "Etc/UTC", "Nowhere/Town", "", "../../etc/passwd", "Europe"):
        failed(phone.set("timezone.name", bad), "not_found")
    failed(phone.set("timezone.name", 1), "bad_value")
    watch.timedate.change(Timezone="Europe/Vilnius")
    assert phone.changed("timezone.name", "Europe/Vilnius")
    assert phone.set("time.set", {"hour": 23, "minute": 59}) == {"key": "time.set", "value": None}
    name, usec, relative, interactive = watch.timedate.calls[-1]
    then = datetime.datetime.fromtimestamp(usec / 1e6)
    assert (name, then.hour, then.minute, then.second, relative, interactive) == ("SetTime", 23, 59, 0, False, False)
    phone.set("date.set", {"year": 2028, "month": 2, "day": 29})
    then = datetime.datetime.fromtimestamp(watch.timedate.calls[-1][1] / 1e6)
    assert (then.year, then.month, then.day) == (2028, 2, 29)
    for bad in ({"year": 2027, "month": 2, "day": 29}, {"year": 1999, "month": 1, "day": 1}, {"year": 2027, "month": 13, "day": 1}, {}, None,
                {"year": "2027", "month": 1, "day": 1}):
        failed(phone.set("date.set", bad), "bad_value")
    for bad in ({"hour": 24, "minute": 0}, {"hour": 1}, {"hour": -1, "minute": 0}, 5):
        failed(phone.set("time.set", bad), "bad_value")
    for key in ("time.now", "date.now", "about.kernel", "bluetooth.powered", "wifi.network"):
        failed(phone.set(key, "x"), "read_only")
    watch.timedate.fail["SetTime"] = "org.freedesktop.timedate1.AutomaticTimeSyncEnabled"
    answer = phone.set("time.set", {"hour": 1, "minute": 1})
    assert failed(answer, "failed") and "AutomaticTimeSync" in answer["msg"]


def test_language(watch, phone):
    phone.hello()
    phone.schema()
    assert [o["label"] for o in phone.fields["language.locale"]["options"]] == ["English", "Polski", "Português", "Português (Brasileiro)"]
    assert phone.set("language.locale", "pt_BR.utf8")["value"] == "pt_BR.utf8"
    assert watch.lipstick.calls == [("selectLocale", "pt_BR.utf8")] and watch.locale.calls == [("SetLocale", ["LANG=pt_BR.utf8"], False)]
    for bad in ("de.utf8", "LANG=x", "", 1):
        failed(phone.set("language.locale", bad), "bad_value")
    # polkit may say no
    watch.locale.fail["SetLocale"] = "org.freedesktop.DBus.Error.InteractiveAuthorizationRequired"
    assert phone.set("language.locale", "en_GB.utf8")["value"] == "en_GB.utf8"
    watch.lipstick.fail["selectLocale"] = "org.freedesktop.DBus.Error.AccessDenied"
    failed(phone.set("language.locale", "pl.utf8"), "failed")


def test_usb(watch, phone):
    phone.hello()
    phone.schema()
    assert phone.set("usb.mode", "adb_mode")["value"] == "adb_mode"
    assert watch.usb.calls == [("set_config", "adb_mode"), ("set_mode", "adb_mode")]
    failed(phone.set("usb.mode", "mtp_mode"), "bad_value")
    watch.usb.outside("charging_only")
    assert phone.changed("usb.mode", "charging_only")
    watch.usb.outside("mtp_mode")
    assert phone.changed("usb.mode", None)


def test_ssh(watch, phone):
    ssh, seen = watch.ssh, watch.notifications.calls
    phone.hello()
    phone.schema()
    f = phone.fields
    assert f["ssh.enabled"]["value"] is True and f["ssh.password"]["value"] is False and f["ssh.password_set"]["value"] is False
    assert f["ssh.enabled"]["confirm"] and f["ssh.password"]["confirm"] and f["ssh.remove_password"]["confirm"] and f["ssh.remove"]["confirm"]
    assert f["ssh.sessions"]["value"] == "2" and f["ssh.hostkey"]["value"] == "SHA256:host" and f["ssh.password"]["if"] == "ssh.enabled"
    assert [(a["key"], a["type"], a.get("min"), a.get("max")) for a in f["ssh.set_password"]["args"]] == [("pass", "secret", 8, 64), ("again", "secret", 8, 64)]
    assert phone.ask(ITEMS, {"list": "sshaccounts"}) == {"items": [{"id": "root", "label": "root"}, {"id": "ceres", "label": "ceres"}], "more": False}
    watch.ssh.change(Accounts=dbus.Array(["root", "ceres", "watchman"], signature="s"))
    assert until(lambda: phone.ask(ITEMS, {"list": "sshaccounts"})["items"][2:] == [{"id": "watchman", "label": "watchman"}], 5)
    fixed = {"id": "root/SHA256:fixed", "label": "service", "account": "root", "detail": "ssh-rsa 3072 SHA256:fixed", "fixed": True}
    assert phone.ask(ITEMS, {"list": "sshkeys"}) == {"items": [fixed], "more": False}
    # The switches
    for key, method in (("ssh.password", "SetPasswordLogin"), ("ssh.enabled", "SetEnabled")):
        for on in (True, False, True):
            assert phone.set(key, on) == {"key": key, "value": on}, key
            assert ssh.calls[-1] == (method, on)
    assert until(lambda: len(seen) == 6) and [s[1] for s in seen[:2]] == ["id-ssh-login-open", "id-ssh-login-off"]
    ssh.change(PasswordLogin=dbus.Boolean(False))
    assert phone.changed("ssh.password", False)
    # The password
    for value, code in (({"pass": "longenough", "again": "another-one"}, "bad_value"), ({"pass": "short", "again": "short"}, "bad_value"),
                        ({"pass": "x" * 65, "again": "x" * 65}, "bad_value"), ({"pass": "longenough"}, "bad_value"),
                        ({"pass": "bad-for-the-helper", "again": "bad-for-the-helper"}, "bad_value"), (None, "bad_value")):
        failed(phone.set("ssh.set_password", value), code)
    assert [c for c in ssh.calls if c[0] == "SetPassword"] == [("SetPassword", "bad-for-the-helper")]
    phone.messages.clear()
    assert phone.set("ssh.set_password", {"pass": "s3cret-Password", "again": "s3cret-Password"}) == {"key": "ssh.set_password", "value": None}
    assert phone.changed("ssh.password_set", True)
    assert phone.set("ssh.password", True)["value"] is True and until(lambda: seen[-1][1] == "id-ssh-login-on")
    assert "s3cret-Password" not in repr(phone.messages) and "s3cret-Password" not in repr(seen)
    assert "s3cret-Password" not in repr(phone.schema())
    assert "s3cret-Password" not in (tmp / "btsyncd.log").read_text(errors="replace")
    assert phone.set("ssh.remove_password", None)["value"] is None and phone.changed("ssh.password_set", False)
    # Two at once: it is said what is, not what was
    phone.set("ssh.password", False)
    ssh.properties["PasswordSet"] = dbus.Boolean(True)
    phone.schema()
    phone.send(SET, {"key": "ssh.remove_password", "value": None})
    phone.send(SET, {"key": "ssh.password", "value": True})
    assert until(lambda: [s[1] for s in seen[-2:]] == ["id-ssh-password-removed", "id-ssh-login-open"]), seen[-3:]
    settle(0.5)
    phone.set("ssh.password", False)
    # Keys
    for line, code in (("BadKey", "bad_key"), ("WeakKey", "weak_key"), ("PrivateKey", "private_key"), ("Exists", "exists"), ("Full", "full")):
        answer = phone.set("ssh.add", {"account": "root", "key": line})
        failed(answer, code)
        assert "secret" not in repr(answer)
    failed(phone.set("ssh.add", {"account": "daemon", "key": "ssh-ed25519 AAAA"}), "not_found")
    failed(phone.set("ssh.add", {"account": "root", "key": "x" * 1025}), "bad_value")
    failed(phone.set("ssh.add", {"account": "root", "key": ""}), "bad_value")
    count = len(seen)
    phone.events()
    assert phone.set("ssh.add", {"account": "ceres", "key": "ssh-ed25519 AAAA x", "name": "PC"})["value"] is None
    assert ssh.calls[-1] == ("AddKey", "ceres", "ssh-ed25519 AAAA x", "PC")
    assert until(lambda: len(seen) == count + 1) and seen[-1][1:] == ("id-ssh-key-added", "ceres/SHA256:new")
    assert {"list": "sshkeys"} in phone.events(0.5)
    new = {"id": "ceres/SHA256:new", "label": "PC", "account": "ceres", "detail": "ssh-ed25519 256 SHA256:new"}
    assert phone.ask(ITEMS, {"list": "sshkeys"})["items"] == [fixed, new]
    failed(phone.set("ssh.remove", {"id": "root/SHA256:fixed"}), "read_only")
    failed(phone.set("ssh.remove", {"id": "ceres/SHA256:none"}), "not_found")
    assert phone.set("ssh.remove", {"id": "ceres/SHA256:new"})["value"] is None
    assert until(lambda: seen[-1][1:] == ("id-ssh-key-removed", "PC, ceres/SHA256:new"))
    assert phone.ask(ITEMS, {"list": "sshkeys"})["items"] == [fixed]
    failed(phone.set("ssh.password_set", True), "read_only")
    # A name is not markup
    ssh.change(Keys=ssh.keys([("root", "SHA256:m", "ssh-ed25519 256", "<img src=x>", False)]))
    assert until(lambda: phone.ask(ITEMS, {"list": "sshkeys"})["items"][0]["label"] == "<img src=x>")
    assert phone.set("ssh.remove", {"id": "root/SHA256:m"})["value"] is None
    assert until(lambda: seen[-1][1:] == ("id-ssh-key-removed", "img src=x, root/SHA256:m"))
    # Connections come without a signal, and are there with the next SCHEMA
    ssh.properties["Sessions"] = dbus.UInt32(7)
    phone.schema()
    assert phone.fields["ssh.sessions"]["value"] == "7"
    # What failed may have done a part of it; what was refused has not
    count = len(seen)
    failed(phone.set("ssh.add", {"account": "root", "key": "WeakKey"}), "weak_key")
    ssh.fail["half"] = None
    answer = phone.set("ssh.password", True)
    failed(answer, "failed")
    assert "secret" not in repr(answer) and until(lambda: len(seen) == count + 1) and seen[-1][1] == "id-ssh-unknown"
    settle(0.3)
    assert len(seen) == count + 1


def test_ssh_phone_gone(watch, phone):
    phone.hello()
    phone.schema()
    watch.ssh.delay = 800
    phone.send(SET, {"key": "ssh.enabled", "value": False})
    assert until(lambda: ("SetEnabled", False) in watch.ssh.calls)
    phone.notify(False)
    assert until(lambda: watch.notifications.calls == [("Notify", "id-ssh-off", "")], 3)
    # It is not answered to the next session
    phone.notify(True)
    phone.hello()
    settle(1)
    assert phone.ask(ITEMS, {"list": "sshkeys"})["items"]


def test_ssh_late(watch, phone):
    phone.hello()
    phone.schema()
    watch.ssh.delay = 9800
    started = time.monotonic()
    failed(phone.set("ssh.enabled", False, 15), "unavailable")
    assert 8 < time.monotonic() - started < 9.5 and watch.notifications.calls == []
    assert until(lambda: watch.notifications.calls == [("Notify", "id-ssh-off", "")], 3)


def test_power(watch, phone):
    phone.hello()
    phone.schema()
    for key, parameter, call in (("power.reboot", [("SetRebootParameter", "")], "Reboot"),
                                 ("power.bootloader", [("SetRebootParameter", "bootloader")], "Reboot"), ("power.off", [], "PowerOff")):
        watch.login.calls.clear()
        assert phone.set(key, None) == {"key": key, "value": None}
        answered = time.monotonic()
        assert watch.login.calls == parameter
        assert until(lambda: watch.login.calls[-1:] and watch.login.calls[-1][0] == call, 3)
        assert watch.login.calls[-1][1] > answered
    failed(phone.set("power.off", True), "bad_value")
    watch.login.calls.clear()
    watch.login.fail["SetRebootParameter"] = "org.freedesktop.DBus.Error.AccessDenied"
    failed(phone.set("power.bootloader", None), "failed")
    assert phone.set("power.reboot", {})["value"] is None
    # It starts also when the phone is gone
    phone.leave()
    assert until(lambda: watch.login.calls[-1][0] == "Reboot", 3)


def test_wifi(watch, phone):
    connman = watch.connman
    phone.hello()
    phone.schema()
    items = phone.ask(ITEMS, {"list": "networks"})["items"]
    assert items[0] == {"id": "wifi_00_home_managed_psk", "label": "Home", "state": "available", "strength": 80, "secure": True, "autoconnect": False}
    assert items[1]["secure"] is False and len(items) == 2
    assert until(lambda: ("Scan",) in connman.calls and {"list": "networks"} in [m[2] for m in phone.messages], 3)
    home = connman.services["wifi_00_home_managed_psk"]
    failed(phone.set("wifi.connect", {"id": "wifi_00_home_managed_psk", "pass": "wrong password"}), "failed")
    assert connman.agent is None
    failed(phone.set("wifi.connect", {"id": "wifi_00_home_managed_psk"}), "failed")
    assert phone.set("wifi.connect", {"id": "wifi_00_home_managed_psk", "pass": "correct horse"}) == {"key": "wifi.connect", "value": None}
    assert home.given == {"Passphrase": "correct horse"} and phone.changed("wifi.network", "Home")
    assert connman.calls.count(("RegisterAgent",)) == connman.calls.count(("UnregisterAgent",)) == 3
    assert phone.ask(ITEMS, {"list": "networks"})["items"][0]["state"] == "connected"
    assert phone.set("wifi.connect", {"id": "wifi_00_home_managed_psk"})["value"] is None
    phone.set("wifi.autoconnect", {"id": "wifi_00_home_managed_psk", "on": True})
    assert home.p["AutoConnect"]
    phone.set("wifi.disconnect", None)
    assert connman.calls[-1][0] == "Disconnect" or ("Disconnect", str(home.path)) in connman.calls
    assert phone.changed("wifi.network", "")
    assert phone.ask(ITEMS, {"list": "networks"})["items"][0]["state"] == "saved"
    failed(phone.set("wifi.disconnect", None), "not_found")
    phone.set("wifi.forget", {"id": "wifi_00_home_managed_psk"})
    assert ("Remove", str(home.path)) in connman.calls
    hidden = connman.services["wifi_00_hidden_managed_psk"]
    phone.set("wifi.hidden", {"ssid": "Zażółć", "pass": "correct horse"})
    assert hidden.given == {"Name": "Zażółć", "Passphrase": "correct horse"}
    for bad, code in (({"id": "wifi_99"}, "not_found"), ({"id": "../../x"}, "not_found"), ({}, "bad_value"), ({"id": 1}, "bad_value"), (None, "bad_value"),
                      ({"id": "wifi_00_home_managed_psk", "pass": "x"}, "bad_value"), ({"id": "wifi_00_home_managed_psk", "pass": "x" * 65}, "bad_value")):
        failed(phone.set("wifi.connect", bad), code)
    failed(phone.set("wifi.hidden", {"ssid": "ż" * 17}), "bad_value")
    # The answer comes before connman has given up; one at a time
    home.slow = True
    start = time.monotonic()
    ident = phone.send(SET, {"key": "wifi.connect", "value": {"id": "wifi_00_home_managed_psk", "pass": "correct horse"}})
    failed(phone.set("wifi.connect", {"id": "wifi_00_open_managed_none"}), "busy")
    assert phone.answer(ident)[0] == SET | 0x80 and 7 < time.monotonic() - start < 9.5
    # A new session does not wait for it
    phone.hello()
    phone.schema()
    assert until(lambda: connman.agent is None, 2)
    assert phone.set("wifi.connect", {"id": "wifi_00_open_managed_none"})["value"] is None
    # Off and on
    assert phone.set("wifi.powered", False)["value"] is False and not connman.wifi.powered
    connman.wifi.outside(True)
    assert phone.changed("wifi.powered", True)
    connman.wifi.powered = False
    phone.events()
    assert phone.set("wifi.powered", False)["value"] is False


def test_agent_is_closed(watch, phone):
    """The password goes to the service it is for, once, and only while connecting"""
    phone.hello()
    phone.schema()

    def request(path):
        got = []
        system.get_object(phone.sender, "/org/asteroidos/btsyncd/connmanagent", introspect=False).RequestInput(
            dbus.ObjectPath(path), dbus.Dictionary({"Passphrase": dbus.Dictionary({}, signature="sv")}, signature="sv"),
            dbus_interface="net.connman.Agent", reply_handler=got.append, error_handler=lambda e: got.append(e.get_dbus_name()))
        assert until(lambda: got)
        return got[0]
    home = watch.connman.services["wifi_00_home_managed_psk"]
    assert str(request(home.path)).startswith("org.freedesktop.DBus.Error")
    home.mute = True
    ident = phone.send(SET, {"key": "wifi.connect", "value": {"id": "wifi_00_home_managed_psk", "pass": "correct horse"}})
    assert until(lambda: home.waiting)
    assert request("/net/connman/service/other") == "net.connman.Agent.Error.Canceled"
    # That one did not use up the answer
    assert request(home.path) == {"Passphrase": "correct horse"}
    assert request(home.path) == "net.connman.Agent.Error.Canceled"
    assert phone.answer(ident)[0] == SET | 0x80


def test_items(watch, phone):
    phone.hello()
    faces = phone.ask(ITEMS, {"list": "faces"})
    assert faces["more"] is False and [(i["id"], i["label"], i["preview"]) for i in faces["items"]] == [
        ("000-default-digital", "Default Digital", True), ("002-analog-70s-classic", "Analog 70s Classic", False),
        ("005-analog-circle-shades", "Analog Circle Shades", False), ("my-face", "My Face", False)]
    for name, count in (("wallpapers", 122), ("zones", 215)):
        ids, after, rounds = [], None, 0
        while True:
            page = phone.ask(ITEMS, {"list": name} if after is None else {"list": name, "after": after})
            ids += [i["id"] for i in page["items"]]
            rounds += 1
            assert len(page["items"]) <= 100
            if not page["more"]:
                break
            after = ids[-1]
        assert len(ids) == len(set(ids)) == count and rounds == (count + 99) // 100, (name, len(ids))
    papers = {i["id"]: i for i in phone.ask(ITEMS, {"list": "wallpapers"})["items"]}
    assert papers["system/011-egil-sjøholt.jpg"]["preview"] and not papers["system/011-egil-sjøholt.jpg"]["user"]
    assert papers["user/phone-000.jpg"]["preview"] and papers["user/phone-000.jpg"]["user"] and not papers["user/phone-001.jpg"]["preview"]
    failed(phone.ask(ITEMS, {"list": "nothing"}), "not_found")
    failed(phone.ask(ITEMS, {"list": "faces", "after": "gone"}), "not_found")
    failed(phone.ask(ITEMS, {"list": "faces", "after": 1}), "bad_request")
    failed(phone.ask(ITEMS, {}), "bad_request")
    for bad in ("../my-face", "/etc/passwd", "weathericons", "my-face.qml", ""):
        failed(phone.set("face.current", bad), "not_found")
    phone.schema()
    phone.events(0.3)
    (USER / "watchfaces/new-face.qml").write_text("")
    assert until(lambda: {"list": "faces"} in [m[2] for m in phone.messages], 3)
    (USER / "wallpapers/full/phone-new.png").write_text("x")
    assert until(lambda: {"list": "wallpapers"} in [m[2] for m in phone.messages], 3)
    assert phone.set("wallpaper.current", "user/phone-new.png")["value"] == "user/phone-new.png"
    (USER / "watchfaces/new-face.qml").unlink()
    (USER / "wallpapers/full/phone-new.png").unlink()
    assert phone.changed("wallpaper.current", None)


def test_previews(watch, phone):
    phone.hello()
    whole = bytes(range(256)) * 100
    for phone.mtu in (517, 185, 23) if type(phone) is Phone else (515,):
        assert phone.ask(PREVIEW, {"list": "faces", "id": "000-default-digital"}) == {"id": "000-default-digital", "mime": "image/webp", "data": whole}
    phone.mtu = 517 if type(phone) is Phone else 515
    assert phone.ask(PREVIEW, {"list": "wallpapers", "id": "system/011-egil-sjøholt.jpg"}) \
        == {"id": "system/011-egil-sjøholt.jpg", "mime": "image/jpeg", "data": b"thumb"}
    for name, ident in (("faces", "my-face"), ("faces", "../../x"), ("faces", "005-analog-circle-shades"), ("wallpapers", "user/phone-001.jpg"),
                        ("wallpapers", "system/../../../../etc/passwd")):
        failed(phone.ask(PREVIEW, {"list": name, "id": ident}), "not_found")
    failed(phone.ask(PREVIEW, {"list": "zones", "id": "Europe/Warsaw"}), "bad_request")
    failed(phone.ask(PREVIEW, {"list": "faces"}), "bad_request")


def test_closed_list(watch, phone):
    """No dconf path, no command: only what is in SCHEMA"""
    phone.hello()
    phone.schema()
    before = dconf("dump", "/")
    for key in ("/desktop/asteroid/watchface", "desktop/asteroid/watchface", "display", "display.", "", "display.aod\n", "Display.aod",
                "quickpanel.on.nothing", "quickpanel.on.", "x" * 4000):
        failed(phone.set(key, True), "unknown_key")
    failed(phone.set(5, True), "bad_request")
    for key in ("face.current", "nightstand.face", "wallpaper.current", "launcher.layout"):
        for bad in ("file:///etc/passwd", "/etc/passwd", "../../../etc/passwd", "system/../../x"):
            assert isinstance(phone.set(key, bad), Failure)
    assert dconf("dump", "/") == before


def test_open_requests(watch, phone):
    """Four at a time; the fifth is answered at once"""
    phone.hello()
    phone.schema()
    watch.mce.delay = 1500
    for _ in range(2):
        ids = [phone.send(SET, {"key": "display.brightness", "value": 50}) for _ in range(6)]
        start = time.monotonic()
        for ident in ids[4:]:
            kind, body = phone.answer(ident)
            assert kind == ERROR and body["code"] == "busy"
        assert time.monotonic() - start < 1
        assert [phone.answer(i)[0] for i in ids[:4]] == [SET | 0x80] * 4
    # Half of the answers of the old session are not given in the new one
    ids = [phone.send(SET, {"key": "display.brightness", "value": 50}) for _ in range(4)]
    phone.hello()
    settle(2)
    assert not [m for m in phone.messages if m[1] in ids], phone.messages
    watch.mce.delay = 200
    # All four wait for the backends of a new session
    phone.hello()
    ids = [phone.send(SCHEMA, {}) for _ in range(4)]
    assert all(phone.answer(i)[0] == SCHEMA | 0x80 for i in ids)
    assert phone.ask(SCHEMA, {})["pages"]


def test_second_phone(watch, phone):
    phone.hello()
    phone.schema()
    chunk = b"\x80\x04\x00\x01\x05\x00" + cbor2.dumps({"v": 1})
    assert phone.write(chunk, device=stubs.OTHER) == "org.bluez.Error.NotPermitted"
    assert phone.set("units.h12", True)["value"] is True
    phone.events(0.3)
    # The first one goes
    watch.devices[stubs.DEVICE].change(Connected=False)
    settle(0.3)
    phone.device = stubs.OTHER
    failed(phone.ask(SCHEMA, {}), "hello")
    phone.hello()
    assert phone.write(chunk, device=stubs.DEVICE) == "org.bluez.Error.NotPermitted"
    # Or is silent for half a minute
    settle(31)
    assert phone.write(chunk, device=stubs.DEVICE) is None
    assert phone.write(chunk, device=stubs.OTHER) == "org.bluez.Error.NotPermitted"


def test_session_end(watch, phone):
    phone.hello()
    phone.schema()
    phone.notify(False)
    dconf("write", NIGHT + "delay", "15")
    watch.mce.outside(DISPLAY + "display_brightness", dbus.Int32(20))
    assert phone.events(0.6) == []
    phone.notify(True)
    failed(phone.ask(SCHEMA, {}), "hello")
    phone.hello()
    phone.schema()
    assert phone.fields["nightstand.delay"]["value"] == 15 and phone.fields["display.brightness"]["value"] == 20
    # A half message before the disconnect is not continued after it
    phone.write(b"\x80\x40\x00\x01\x05\x00" + b"x" * 10)
    watch.devices[stubs.DEVICE].change(Connected=False)
    settle(0.3)
    phone.write(b"\x01" + b"x" * 54)
    phone.hello()
    assert phone.schema()


def test_bluez_gone(watch, phone):
    """bluetoothd ends without a word: nothing is watched any more"""
    phone.hello()
    phone.schema()
    watch.bluez.name.get_bus().release_name("org.bluez")
    settle(0.5)
    dconf("write", NIGHT + "delay", "20")
    assert phone.events(0.6) == []
    failed(phone.ask(SCHEMA, {}), "hello")


def test_signals_after_the_end(watch, phone):
    """A signal that was on its way when the session ended"""
    phone.hello()
    phone.schema()
    for i in range(60):
        for _ in range(3):
            phone.send(ITEMS, {"list": "wallpapers"})
        done = []
        system.get_object(phone.sender, phone.paths[RESPONSE], introspect=False).StopNotify(
            dbus_interface="org.bluez.GattCharacteristic1", reply_handler=lambda: done.append(1), error_handler=done.append)
        for n in range(4):
            watch.pulse.pulse.outside((i + n) % 11)
            watch.mce.outside(DISPLAY + "display_brightness", dbus.Int32(10 * (n + 1)))
            watch.timedate.change(Timezone=f"Asia/Zone_{n:03}")
            watch.connman.changed()
            watch.connman.wifi.outside(bool(n % 2))
        assert until(lambda: done)
        assert phone.process.poll() is None, "btsyncd is gone"
        phone.hello()
        phone.schema()
        phone.messages.clear()
    watch.timedate.change(Timezone="Europe/Warsaw")
    assert phone.changed("timezone.name", "Europe/Warsaw")


def test_late_service(watch, phone):
    """What answers after SCHEMA comes later"""
    watch.mce.delay = 6000
    phone.hello()
    start = time.monotonic()
    phone.schema()
    assert time.monotonic() - start < 5 and "display.brightness" not in phone.fields
    watch.mce.delay = 0
    assert until(lambda: {"schema": True} in [m[2] for m in phone.messages], 15)
    settle(1)
    phone.schema()
    assert phone.fields["display.brightness"]["value"] == 60
    assert phone.set("display.brightness", 70)["value"] == 70


def test_scans(watch, phone):
    """A phone that asks for the list again whenever it changes does not keep the radio scanning"""
    phone.hello()
    phone.schema()
    end = time.monotonic() + 3
    asked = 0
    while time.monotonic() < end:
        phone.ask(ITEMS, {"list": "networks"})
        asked += 1
        until(lambda: {"list": "networks"} in [m[2] for m in phone.messages], 0.7)
        phone.events()
    assert watch.connman.calls.count(("Scan",)) == 1 and asked > 2
    # Nothing new, no event
    phone.events(0.8)
    watch.connman.changed()
    assert phone.events(1) == []
    watch.connman.services["wifi_00_open_managed_none"].outside("State", "online")
    assert phone.changed("wifi.network", "Open") and until(lambda: {"list": "networks"} in [m[2] for m in phone.messages], 3)


def test_write_options(watch, phone):
    phone.hello()
    assert phone.write(b"\x80\x00", offset=dbus.UInt16(1)) == "org.bluez.Error.InvalidOffset"
    assert phone.ask(ITEMS, {"list": "faces"})["items"]


def test_streams(watch, phone):
    """The broken streams of the test vectors"""
    vectors = json.load(open(sys.argv[2], encoding="utf-8"))
    phone.hello()
    phone.schema()
    for stream in vectors["streams"]:
        for chunk in stream["chunks"]:
            phone.write(bytes.fromhex(chunk))
        settle(0.05)
        wanted = [m["id"] for m in stream["messages"]]
        assert [m[1] for m in phone.messages if m[0] != CHANGED] == wanted, (stream["name"], phone.messages)
        phone.messages.clear()
    for body in vectors["bodies_bad"]:
        kind, answer = phone.answer(phone.send(SET, None, raw=bytes.fromhex(body["cbor"])))
        assert kind == ERROR and answer["code"] == "bad_request", body["name"]


def test_without_anything(watch, phone):
    """Hidden rather than broken"""
    start = time.monotonic()
    phone.hello()
    pages = phone.schema()
    assert time.monotonic() - start < 5
    ids = [p["id"] for p in pages]
    assert not {"sound", "timezone", "wifi", "usb", "power"} & set(ids), ids
    assert {"display", "nightstand", "quickpanel", "face", "wallpaper", "launcher", "units", "about"} <= set(ids)
    assert "display.brightness" not in phone.fields and "display.aod" in phone.fields and "time.set" not in phone.fields
    for key, value in (("display.brightness", 50), ("wifi.powered", True), ("power.off", None), ("sound.volume", 50), ("usb.mode", "adb_mode"),
                       ("timezone.name", "Europe/Warsaw"), ("time.set", {"hour": 1, "minute": 1})):
        failed(phone.set(key, value), "unavailable")
    assert phone.set("display.aod", False)["value"] is False
    failed(phone.set("language.locale", "en_GB.utf8"), "unavailable")
    assert phone.ask(ITEMS, {"list": "zones"}) == {"items": [], "more": False}


test_without_anything.without = ("mce", "timedate", "locale", "lipstick", "login", "usb", "connman", "pulse")


def test_noise(watch, phone):
    """Random and half right writes; the daemon stays up and goes on"""
    rnd = random.Random(1)
    phone.hello()
    phone.schema()
    keys = [k for k in phone.fields if not k.startswith("power.")]

    def value(depth=0):
        return rnd.choice([None, True, False, rnd.randint(-5, 120), 2 ** 62, -2 ** 63, "", "x", "lockButton", rnd.choice(keys), b"\0\xff",
                           [] if depth else [value(1) for _ in range(rnd.randint(0, 5))],
                           {} if depth else {rnd.choice(["id", "pass", "hour", "minute", "on", "ssid", "year"]): value(1) for _ in range(rnd.randint(0, 4))}])
    for i in range(1500):
        choice = rnd.random()
        if choice < 0.3:
            phone.write(bytes(rnd.randrange(256) for _ in range(rnd.randint(0, 600))))
        elif choice < 0.6:
            phone.send(rnd.choice([SCHEMA, SET, ITEMS, PREVIEW]), {"key": rnd.choice(keys), "value": value(), "list": rnd.choice(
                ["faces", "wallpapers", "zones", "networks", "x"]), "id": value()})
        elif choice < 0.8:
            data = bytearray(cbor2.dumps({"key": rnd.choice(keys), "value": value()}))
            for _ in range(rnd.randint(1, 4)):
                data[rnd.randrange(len(data))] = rnd.randrange(256)
            phone.send(SET, None, raw=bytes(data))
        elif choice < 0.82:
            phone.send(HELLO, {"v": 1})
        else:
            phone.write(bytes([0x80 | rnd.randrange(2)]) + rnd.randrange(5000).to_bytes(2, "little") + bytes(rnd.randrange(256) for _ in range(rnd.randint(0, 300))))
        assert phone.process.poll() is None, "btsyncd is gone"
        if i % 100 == 0:
            settle(0.05)
            phone.messages.clear()
    settle(9)
    phone.messages.clear()
    phone.hello()
    assert phone.schema()


GATT = "flags small_mtu agent_is_closed ssh ssh_phone_gone ssh_late second_phone session_end bluez_gone signals_after_the_end write_options schema".split()


def desk_schema(watch, desk):
    """What the phone has, without SSH"""
    phone = Phone(watch, sys.argv[1])
    try:
        phone.hello()
        wanted = [p for p in phone.schema() if p["id"] != "ssh"]
    finally:
        phone.stop()
    desk.hello()
    failed(desk.set("ssh.enabled", False), "unknown_key")
    pages = desk.schema()
    assert [p["id"] for p in pages] == [p["id"] for p in wanted]
    clock = ("time.now", "date.now", "about.uptime")
    plain = lambda ps: [f for p in ps for f in p["fields"] if f["key"] not in clock]
    assert plain(pages) == plain(wanted)
    for key, value in (("ssh.enabled", False), ("ssh.password", True), ("ssh.add", {"account": "root", "key": "x"}), ("ssh.nothing", 1)):
        failed(desk.set(key, value), "unknown_key")
    for name in ("sshkeys", "sshaccounts"):
        failed(desk.ask(ITEMS, {"list": name}), "not_found")
    assert watch.ssh.calls == [], watch.ssh.calls


def desk_beside_phone(watch, desk):
    """Two sessions, with the same ids, that see each other's changes"""
    phone, other = Phone(watch, sys.argv[1]), Desk(watch, desk.binary)
    try:
        for one in (phone, desk, other):
            one.hello()
            one.schema()
            one.next = 100
        assert desk.set("display.brightness", 20)["value"] == 20
        assert phone.changed("display.brightness", 20) and other.changed("display.brightness", 20)
        assert phone.set("units.h12", True)["value"] is True
        assert desk.changed("units.h12", True) and other.changed("units.h12", True)
        assert other.ask(ITEMS, {"list": "faces"}) == phone.ask(ITEMS, {"list": "faces"}) == desk.ask(ITEMS, {"list": "faces"})
        # Over the limit of one the others are served
        watch.mce.delay = 1000
        ids = [desk.send(SET, {"key": "display.brightness", "value": 50}) for _ in range(5)]
        assert desk.answer(ids[4])[1]["code"] == "busy"
        assert phone.set("units.fahrenheit", True)["value"] is True
        watch.mce.delay = 0
        assert all(desk.answer(i)[0] == SET | 0x80 for i in ids[:4])
        # One goes, the others do not notice
        other.leave()
        assert until(lambda: other.process.poll() is not None)
        assert other.process.returncode == 0
        phone.notify(False)
        assert desk.set("nightstand.delay", 10)["value"] == 10
    finally:
        phone.stop()
        other.stop()


def desk_ends(watch, desk):
    """With the connection, and with a packet that is none"""
    for bad in (b"\x02\x01\x01\x00a", b"\x00\x02\x01\x00a", b"\x01\x02\x01\x00a", b"\x01\x03\x01\x00a", b"\x01\x01\x00\x00", b"\x01\x01\x01\x02", b"SSH-2.0"):
        d = Desk(watch, desk.binary)
        d.hello()
        d.packets(bad)
        assert until(lambda: d.process.poll() is not None), bad
        assert d.process.returncode == 0, d.process.returncode
        d.stop()
    # In pieces
    for byte in struct.pack("<BBH", 1, 1, 10) + b"\x80\x04\x00\x01\x05\x00" + cbor2.dumps({"v": 1}):
        desk.packets(bytes([byte]))
    assert desk.answer(5)[1] == {"v": 1}


def desk_does_not_read(watch, desk):
    """It is not read either, and loses nothing"""
    desk.hello()
    GLib.source_remove(desk.source)
    desk.next = 1000
    request = b"\x80" + struct.pack("<HBH", 1, SCHEMA, 7) + b"\xa0"
    packet = struct.pack("<BBH", 1, 1, len(request)) + request
    sent, end = 0, time.monotonic() + 30
    quiet = time.monotonic()
    while time.monotonic() - quiet < 2:
        assert time.monotonic() < end, sent
        try:
            sent += desk.socket.send(packet)
            quiet = time.monotonic()
        except BlockingIOError:
            settle(0.02)
    rss = int(re.search(r"VmRSS:\s+(\d+)", pathlib.Path(f"/proc/{desk.process.pid}/status").read_text()).group(1))
    before = len(desk.messages)
    desk.source = GLib.io_add_watch(desk.socket.fileno(), GLib.PRIORITY_DEFAULT, GLib.IOCondition.IN | GLib.IOCondition.HUP, desk.readable)
    assert until(lambda: len(desk.messages) - before >= sent // len(packet), 60), (sent // len(packet), len(desk.messages))
    assert desk.process.poll() is None and rss < 600000, rss


def desk_stranger(watch, desk):
    """Not a socket"""
    assert subprocess.run([desk.binary], stdin=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20).returncode == 1


def main():
    files()
    wanted = sys.argv[3:]
    desk = pathlib.Path(sys.argv[1]).with_name("watch-settings")
    tests = [(n[5:], t, Phone, sys.argv[1]) for n, t in globals().items() if n.startswith("test_")]
    tests += [("desk " + n, t, Desk, str(desk)) for n, t, _, _ in tests if n not in GATT]
    tests += [("desk " + n[5:], t, Desk, str(desk)) for n, t in globals().items() if n.startswith("desk_")]
    tests = [t for t in tests if not wanted or t[0] in wanted or t[0].replace(" ", "_") in wanted]
    bad = 0
    for name, test, kind, binary in tests:
        dconf("reset", "-f", "/")
        files()
        watch = Watch(getattr(test, "without", ()))
        log = tmp / "btsyncd.log"
        log.write_bytes(b"")
        phone, problem = None, ""
        try:
            phone = kind(watch, binary)
            test(watch, phone)
        except Exception:
            problem = traceback.format_exc()
        if phone:
            code = phone.stop()
            if code is not None:
                problem += f"it ended with {code}\n"
        text = log.read_text(errors="replace")
        for line in text.splitlines():
            if "ERROR: AddressSanitizer" in line or "runtime error" in line or "ASSERT" in line:
                problem += line + "\n"
        print(("ok   " if not problem else "FAIL ") + name, flush=True)
        if problem:
            bad += 1
            print(problem)
            print("\n".join(text.splitlines()[-30:]))
        watch.close()
        settle(0.2)
    print(f"{len(tests)} tests, {bad} failed")
    sys.exit(bad != 0)


main()

# SPDX-License-Identifier: GPL-3.0-or-later
"""What the settings service talks to on the watch, on private buses: BlueZ, MCE, timedate1, locale1, login1, connman,
usb_moded, the launcher, systemd of the session and PulseAudio. dconf is the real one."""
import time

import dbus
import dbus.server
import dbus.service
from gi.repository import GLib

PROPERTIES = "org.freedesktop.DBus.Properties"
DEVICE = "/org/bluez/hci0/dev_00"
OTHER = "/org/bluez/hci0/dev_01"


class Object(dbus.service.Object):
    """An object with properties; methods that were called are in calls"""
    interface = ""

    def __init__(self, bus, name, path, **properties):
        self.properties = properties
        self.calls = []
        self.fail = {}
        if name:
            self.name = dbus.service.BusName(name, bus, do_not_queue=True)
        super().__init__(bus, path)

    def called(self, name, *args):
        self.calls.append((name, *args))
        if name in self.fail:
            raise dbus.DBusException("refused", name=self.fail[name])

    @dbus.service.method(PROPERTIES, "ss", "v")
    def Get(self, interface, name):
        return self.properties[name]

    @dbus.service.method(PROPERTIES, "s", "a{sv}")
    def GetAll(self, interface):
        return dbus.Dictionary(self.properties, signature="sv")

    @dbus.service.signal(PROPERTIES, "sa{sv}as")
    def PropertiesChanged(self, interface, changed, invalidated):
        pass

    def change(self, **changed):
        self.properties.update(changed)
        self.PropertiesChanged(self.interface, dbus.Dictionary(changed, signature="sv"), dbus.Array([], signature="s"))


class BluezRoot(dbus.service.Object):
    def __init__(self, bus):
        self.name = dbus.service.BusName("org.bluez", bus)
        super().__init__(bus, "/")

    @dbus.service.method("org.freedesktop.DBus.ObjectManager", "", "a{oa{sa{sv}}}")
    def GetManagedObjects(self):
        empty = dbus.Dictionary({}, signature="sv")
        return {"/org/bluez/hci0": {"org.bluez.Adapter1": {"Powered": True}, "org.bluez.GattManager1": empty,
                                    "org.bluez.LEAdvertisingManager1": empty},
                DEVICE: {"org.bluez.Device1": {"Connected": True, "Alias": "phone", "ServicesResolved": True}}}

    @dbus.service.signal("org.freedesktop.DBus.ObjectManager", "oa{sa{sv}}")
    def InterfacesAdded(self, path, interfaces):
        pass


class BluezAdapter(dbus.service.Object):
    def __init__(self, bus):
        self.application = None
        super().__init__(bus, "/org/bluez/hci0")

    @dbus.service.method("org.bluez.GattManager1", "oa{sv}", "", sender_keyword="sender")
    def RegisterApplication(self, path, options, sender):
        self.application = (sender, path)

    @dbus.service.method("org.bluez.GattManager1", "o", "")
    def UnregisterApplication(self, path):
        pass

    @dbus.service.method("org.bluez.LEAdvertisingManager1", "oa{sv}", "")
    def RegisterAdvertisement(self, path, options):
        pass

    @dbus.service.method("org.bluez.LEAdvertisingManager1", "o", "")
    def UnregisterAdvertisement(self, path):
        pass


class Device(Object):
    interface = "org.bluez.Device1"


class Mce(Object):
    def __init__(self, bus):
        self.config = {"/system/osso/dsm/display/display_brightness": dbus.Int32(60),
                       "/system/osso/dsm/display/als_enabled": dbus.Boolean(True),
                       "/system/osso/dsm/display/use_low_power_mode": dbus.Boolean(False),
                       "/system/osso/dsm/display/wrist_sensor_enabled": dbus.Boolean(False),
                       "/system/osso/dsm/display/wrist_sensor_available": dbus.Int32(1),
                       "/system/osso/dsm/powerkey/actions_gesture4": dbus.String("unblank")}
        self.charger = "none"
        self.delay = 0
        super().__init__(bus, "com.nokia.mce", "/com/nokia/mce/request")
        self.signals = MceSignal(bus)

    @dbus.service.method("com.nokia.mce.request", "o", "v", async_callbacks=("ok", "failed"))
    def get_config(self, key, ok, failed):
        GLib.timeout_add(self.delay, lambda: ok(self.config[key]))

    @dbus.service.method("com.nokia.mce.request", "ov", "b", async_callbacks=("ok", "failed"))
    def set_config(self, key, value, ok, failed):
        self.called("set_config", str(key), value)
        if key not in self.config or type(value) is not type(self.config[key]):
            raise dbus.DBusException("bad type", name="org.freedesktop.DBus.Error.InvalidArgs")
        self.outside(key, value)
        GLib.timeout_add(self.delay, lambda: ok(True))

    @dbus.service.method("com.nokia.mce.request", "", "s")
    def get_charger_type(self):
        return self.charger

    def outside(self, key, value):
        self.config[key] = value
        self.signals.config_change_ind(key, value)


class MceSignal(dbus.service.Object):
    def __init__(self, bus):
        super().__init__(bus, "/com/nokia/mce/signal")

    @dbus.service.signal("com.nokia.mce.signal", "sv")
    def config_change_ind(self, key, value):
        pass


class Timedate(Object):
    interface = "org.freedesktop.timedate1"
    zones = ["Africa/Abidjan", "America/Argentina/Buenos_Aires", "CET", "Etc/UTC", "Zulu"] \
        + [f"Asia/Zone_{i:03}" for i in range(210)] + ["Europe/Warsaw", "Europe/Vilnius"]

    def __init__(self, bus):
        super().__init__(bus, "org.freedesktop.timedate1", "/org/freedesktop/timedate1", Timezone="Europe/Warsaw")

    @dbus.service.method("org.freedesktop.timedate1", "", "as")
    def ListTimezones(self):
        return self.zones

    @dbus.service.method("org.freedesktop.timedate1", "sb", "")
    def SetTimezone(self, zone, interactive):
        self.called("SetTimezone", str(zone), bool(interactive))
        self.change(Timezone=zone)

    @dbus.service.method("org.freedesktop.timedate1", "xbb", "")
    def SetTime(self, usec, relative, interactive):
        self.called("SetTime", int(usec), bool(relative), bool(interactive))


class Locale(Object):
    def __init__(self, bus):
        super().__init__(bus, "org.freedesktop.locale1", "/org/freedesktop/locale1")

    @dbus.service.method("org.freedesktop.locale1", "asb", "")
    def SetLocale(self, locale, interactive):
        self.called("SetLocale", [str(x) for x in locale], bool(interactive))


class Lipstick(Object):
    def __init__(self, bus):
        super().__init__(bus, "org.nemomobile.lipstick", "/org/nemomobile/lipstick/localemanager")

    @dbus.service.method("org.nemomobile.lipstick", "s", "")
    def selectLocale(self, locale):
        self.called("selectLocale", str(locale))


class Systemd(Object):
    def __init__(self, bus):
        super().__init__(bus, "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
                         Environment=dbus.Array(["HOME=/x", "LANG=pl_PL.utf8"], signature="s"))


class Login(Object):
    def __init__(self, bus):
        super().__init__(bus, "org.freedesktop.login1", "/org/freedesktop/login1")

    @dbus.service.method("org.freedesktop.login1.Manager", "", "s")
    def CanReboot(self):
        return "yes"

    @dbus.service.method("org.freedesktop.login1.Manager", "", "s")
    def CanRebootParameter(self):
        return "yes"

    @dbus.service.method("org.freedesktop.login1.Manager", "", "s")
    def CanPowerOff(self):
        return "yes"

    @dbus.service.method("org.freedesktop.login1.Manager", "s", "")
    def SetRebootParameter(self, parameter):
        self.called("SetRebootParameter", str(parameter))

    @dbus.service.method("org.freedesktop.login1.Manager", "b", "")
    def Reboot(self, interactive):
        self.called("Reboot", time.monotonic())

    @dbus.service.method("org.freedesktop.login1.Manager", "b", "")
    def PowerOff(self, interactive):
        self.called("PowerOff", time.monotonic())


class Ssh(Object):
    interface = "org.asteroidos.Ssh1"
    FIXED = ("root", "SHA256:fixed", "ssh-rsa 3072", "service", True)

    def __init__(self, bus):
        self.delay = 0
        self.busy = 0
        super().__init__(bus, "org.asteroidos.Ssh1", "/org/asteroidos/Ssh", Enabled=True, PasswordLogin=False, PasswordSet=False,
                         Sessions=dbus.UInt32(2), HostKey="SHA256:host", Keys=self.keys([self.FIXED]))

    def keys(self, entries):
        return dbus.Array([dbus.Struct(e, signature="ssssb") for e in entries], signature="(ssssb)")

    @dbus.service.method(PROPERTIES, "s", "a{sv}", async_callbacks=("ok", "failed"))
    def GetAll(self, interface, ok, failed):
        GLib.timeout_add(max(0, int((self.busy - time.monotonic()) * 1000)), lambda: ok(dbus.Dictionary(self.properties, signature="sv")))

    def refuse(self, code):
        raise dbus.DBusException("something secret", name="org.asteroidos.Ssh1.Error." + code)

    @dbus.service.method("org.asteroidos.Ssh1", "b", "", async_callbacks=("ok", "failed"))
    def SetEnabled(self, on, ok, failed):
        self.called("SetEnabled", bool(on))
        # One call at a time, as the service
        self.busy = time.monotonic() + self.delay / 1000
        self.change(Enabled=dbus.Boolean(on), Sessions=dbus.UInt32(0))
        GLib.timeout_add(self.delay, lambda: ok())

    @dbus.service.method("org.asteroidos.Ssh1", "b", "")
    def SetPasswordLogin(self, on):
        self.called("SetPasswordLogin", bool(on))
        if "half" in self.fail:
            self.properties["PasswordLogin"] = dbus.Boolean(on)
            self.refuse("Failed")
        self.change(PasswordLogin=dbus.Boolean(on))

    @dbus.service.method("org.asteroidos.Ssh1", "s", "")
    def SetPassword(self, password):
        self.called("SetPassword", str(password))
        if password.startswith("bad"):
            self.refuse("BadPassword")
        self.change(PasswordSet=dbus.Boolean(True))

    @dbus.service.method("org.asteroidos.Ssh1", "", "")
    def RemovePassword(self):
        self.called("RemovePassword")
        self.change(PasswordSet=dbus.Boolean(False), PasswordLogin=dbus.Boolean(False))

    @dbus.service.method("org.asteroidos.Ssh1", "sss", "s")
    def AddKey(self, account, line, name):
        self.called("AddKey", str(account), str(line), str(name))
        if line in ("BadKey", "WeakKey", "PrivateKey", "Exists", "Full"):
            self.refuse(str(line))
        self.change(Keys=self.keys([*self.properties["Keys"], (account, "SHA256:new", "ssh-ed25519 256", name, False)]))
        return "SHA256:new"

    @dbus.service.method("org.asteroidos.Ssh1", "ss", "")
    def RemoveKey(self, account, ident):
        self.called("RemoveKey", str(account), str(ident))
        if ident == "SHA256:fixed":
            self.refuse("Fixed")
        self.change(Keys=self.keys([k for k in self.properties["Keys"] if (k[0], k[1]) != (account, ident)]))


class Notifications(Object):
    def __init__(self, bus):
        super().__init__(bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications")

    @dbus.service.method("org.freedesktop.Notifications", "susssasa{sv}i", "u")
    def Notify(self, app, replaces, icon, summary, body, actions, hints, timeout):
        if app == "SSH":
            self.called("Notify", str(summary), str(body))
        return dbus.UInt32(1)


class Usb(Object):
    def __init__(self, bus):
        self.mode = "developer_mode"
        super().__init__(bus, "com.meego.usb_moded", "/com/meego/usb_moded")

    @dbus.service.method("com.meego.usb_moded", "", "s")
    def get_modes(self):
        return "developer_mode, adb_mode, mtp_mode"

    @dbus.service.method("com.meego.usb_moded", "", "s")
    def get_config(self):
        return self.mode

    @dbus.service.method("com.meego.usb_moded", "s", "s")
    def set_config(self, mode):
        self.called("set_config", str(mode))
        self.mode = mode
        return mode

    @dbus.service.method("com.meego.usb_moded", "s", "s")
    def set_mode(self, mode):
        self.called("set_mode", str(mode))
        raise dbus.DBusException("no cable", name="com.meego.usb_moded.Error")

    @dbus.service.signal("com.meego.usb_moded", "sss")
    def sig_usb_config_ind(self, section, key, value):
        pass

    def outside(self, mode):
        self.mode = mode
        self.sig_usb_config_ind("usbmode", "mode", mode)


class Connman(Object):
    def __init__(self, bus):
        self.agent = None
        self.services = {}
        super().__init__(bus, "net.connman", "/")
        self.bus = bus
        self.wifi = Technology(bus, self)
        for n, (ident, name, security) in enumerate((("wifi_00_home_managed_psk", "Home", "psk"), ("wifi_00_open_managed_none", "Open", "none"),
                                                     ("wifi_00_hidden_managed_psk", "", "psk"))):
            self.services[ident] = NetworkService(bus, self, "/net/connman/service/" + ident, dict(
                Type="wifi", Name=name, State="idle", Strength=dbus.Byte(80 - n), Favorite=dbus.Boolean(False),
                AutoConnect=dbus.Boolean(False), Security=dbus.Array([security], signature="s")))

    @dbus.service.method("net.connman.Manager", "", "a(oa{sv})")
    def GetServices(self):
        return [(s.path, s.p) for s in self.services.values()]

    @dbus.service.method("net.connman.Manager", "o", "", sender_keyword="sender")
    def RegisterAgent(self, path, sender):
        self.called("RegisterAgent")
        self.agent = (sender, path)

    @dbus.service.method("net.connman.Manager", "o", "")
    def UnregisterAgent(self, path):
        self.called("UnregisterAgent")
        self.agent = None

    @dbus.service.signal("net.connman.Manager", "a(oa{sv})ao")
    def ServicesChanged(self, changed, removed):
        pass

    def changed(self):
        self.ServicesChanged(dbus.Array([], signature="(oa{sv})"), dbus.Array([], signature="o"))


class Technology(dbus.service.Object):
    def __init__(self, bus, manager):
        self.manager = manager
        self.powered = True
        super().__init__(bus, "/net/connman/technology/wifi")

    @dbus.service.method("net.connman.Technology", "", "a{sv}")
    def GetProperties(self):
        return {"Powered": dbus.Boolean(self.powered), "Type": "wifi"}

    @dbus.service.method("net.connman.Technology", "sv", "")
    def SetProperty(self, name, value):
        self.manager.called("SetProperty", str(name), bool(value))
        if self.powered == bool(value):
            raise dbus.DBusException("already", name="net.connman.Error.AlreadyEnabled")
        self.outside(bool(value))

    @dbus.service.method("net.connman.Technology", "", "")
    def Scan(self):
        self.manager.called("Scan")

    @dbus.service.signal("net.connman.Technology", "sv")
    def PropertyChanged(self, name, value):
        pass

    def outside(self, powered):
        self.powered = powered
        self.PropertyChanged("Powered", dbus.Boolean(powered))


class NetworkService(dbus.service.Object):
    def __init__(self, bus, manager, path, p):
        self.manager, self.path, self.p = manager, dbus.ObjectPath(path), dbus.Dictionary(p, signature="sv")
        self.password, self.slow, self.given = "correct horse", False, None
        self.mute, self.waiting = False, False
        super().__init__(bus, path)

    @dbus.service.method("net.connman.Service", "", "", async_callbacks=("ok", "failed"))
    def Connect(self, ok, failed):
        def connected():
            self.p["State"], self.p["Favorite"] = "online", dbus.Boolean(True)
            self.manager.changed()
            ok()

        def answered(fields):
            self.given = {str(k): str(v) for k, v in fields.items()}
            if self.slow:
                return
            if self.given.get("Passphrase") == self.password:
                return connected()
            # Asks again, as connman does
            ask(lambda fields: failed(dbus.DBusException("again", name="net.connman.Error.Test")))

        def ask(then):
            fields = {"Passphrase": dbus.Dictionary({"Type": "psk", "Requirement": "mandatory"}, signature="sv")}
            if not self.p["Name"]:
                fields["Name"] = dbus.Dictionary({"Type": "string", "Requirement": "mandatory"}, signature="sv")
            sender, path = self.manager.agent
            self.manager.bus.get_object(sender, path, introspect=False).RequestInput(
                self.path, dbus.Dictionary(fields, signature="sv"), dbus_interface="net.connman.Agent", reply_handler=then,
                error_handler=lambda e: failed(dbus.DBusException("canceled", name="net.connman.Error.OperationCanceled")))

        if self.mute:
            self.waiting = True
            return None
        if self.p["State"] == "online":
            return failed(dbus.DBusException("already", name="net.connman.Error.AlreadyConnected"))
        if "none" in self.p["Security"]:
            return connected()
        ask(answered)

    @dbus.service.method("net.connman.Service", "", "")
    def Disconnect(self):
        self.manager.called("Disconnect", str(self.path))
        self.p["State"] = "idle"
        self.manager.changed()

    @dbus.service.method("net.connman.Service", "", "")
    def Remove(self):
        self.manager.called("Remove", str(self.path))
        self.p["Favorite"] = dbus.Boolean(False)

    @dbus.service.method("net.connman.Service", "sv", "")
    def SetProperty(self, name, value):
        self.manager.called("SetProperty", str(self.path), str(name), bool(value))
        self.outside(name, value)

    @dbus.service.signal("net.connman.Service", "sv")
    def PropertyChanged(self, name, value):
        pass

    def outside(self, name, value):
        self.p[name] = value
        self.PropertyChanged(name, value)


class PulseLookup(Object):
    def __init__(self, bus, address):
        super().__init__(bus, "org.pulseaudio.Server", "/org/pulseaudio/server_lookup1", Address=address)


class Pulse(dbus.service.Object):
    """The same object on every connection to the private socket"""
    SUPPORTS_MULTIPLE_CONNECTIONS = True

    def __init__(self):
        self.count, self.step = 11, 5
        super().__init__()

    @dbus.service.method(PROPERTIES, "s", "a{sv}")
    def GetAll(self, interface):
        return {"StepCount": dbus.UInt32(self.count), "CurrentStep": dbus.UInt32(self.step)}

    @dbus.service.method(PROPERTIES, "ssv", "")
    def Set(self, interface, name, value):
        assert name == "CurrentStep" and isinstance(value, dbus.UInt32) and value < self.count
        self.outside(int(value))

    @dbus.service.signal("com.Meego.MainVolume2", "uu")
    def StepsUpdated(self, count, step):
        pass

    def outside(self, step):
        self.step = step
        self.StepsUpdated(self.count, step)


class PulseServer:
    def __init__(self, address):
        self.pulse = Pulse()
        self.server = dbus.server.Server(address)
        self.server.on_connection_added.append(self.added)
        self.server.on_connection_removed.append(self.removed)

    def added(self, connection):
        self.pulse.add_to_connection(connection, "/com/meego/mainvolume2")

    def removed(self, connection):
        try:
            self.pulse.remove_from_connection(connection, "/com/meego/mainvolume2")
        except LookupError:
            pass

// SPDX-License-Identifier: GPL-3.0-or-later
// watch-packaged: the service for files and packages of the watch manager, over GATT,
// registered in BlueZ for as long as the process runs, and on a Unix socket. docs/protocol.md
#include "server.h"
#include "streams.h"
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <getopt.h>
#include <sys/inotify.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-daemon.h>
#include <systemd/sd-event.h>
#include <unistd.h>

namespace {

const char appPath[] = "/org/asteroidos/watchpackaged";
const char servicePath[] = "/org/asteroidos/watchpackaged/service0";
const char requestPath[] = "/org/asteroidos/watchpackaged/service0/request";
const char responsePath[] = "/org/asteroidos/watchpackaged/service0/response";
const char dataPath[] = "/org/asteroidos/watchpackaged/service0/data";
const char characteristicInterface[] = "org.bluez.GattCharacteristic1";
const char bluez[] = "org.bluez";
const char systemd[] = "org.freedesktop.systemd1";
const uint64_t retryUsec = 30000000;

class Daemon : public Host {
public:
    explicit Daemon(const Config &c) : config(c) {}

    int run()
    {
        int r;
        sigset_t signals;
        sigemptyset(&signals);
        sigaddset(&signals, SIGTERM);
        sigaddset(&signals, SIGINT);
        sigprocmask(SIG_BLOCK, &signals, nullptr);
        if ((r = sd_event_default(&event)) < 0 || (r = sd_event_add_signal(event, nullptr, SIGTERM, nullptr, nullptr)) < 0 ||
            (r = sd_event_add_signal(event, nullptr, SIGINT, nullptr, nullptr)) < 0)
            return failed("event loop", r);
        if ((r = sd_bus_open_system(&bus)) < 0 || (r = sd_bus_attach_event(bus, event, 0)) < 0 ||
            (r = sd_bus_set_exit_on_disconnect(bus, 1)) < 0)
            return failed("system bus", r);
        if ((r = addObjects()) < 0)
            return failed("objects", r);
        if ((r = addMatches()) < 0)
            return failed("matches", r);
        // A change from here on comes as a signal
        systemdOwner = ownerOf(systemd);
        if ((r = sd_event_add_time(event, &timer, CLOCK_BOOTTIME, 0, 100000, onTimer, this)) < 0 ||
            (r = sd_event_source_set_enabled(timer, SD_EVENT_OFF)) < 0 ||
            (r = sd_event_add_time(event, &retry, CLOCK_BOOTTIME, 0, 1000000, onRetry, this)) < 0 ||
            (r = sd_event_source_set_enabled(retry, SD_EVENT_OFF)) < 0)
            return failed("timer", r);
        if ((r = sd_event_add_inotify(event, nullptr, config.state.c_str(), IN_MOVED_TO | IN_DELETE, onFile, this)) < 0)
            return failed(config.state.c_str(), r);
        Server s(*this, config);
        server = &s;
        Streams streams(event, s, [this] { schedule(); });
        if ((r = sd_listen_fds(1)) < 0 || (r && (r = streams.listen(SD_LISTEN_FDS_START, "watchman")) < 0))
            return failed("socket", r);
        setOwner(ownerOf(bluez));
        sd_notify(0, "READY=1");
        schedule();
        r = sd_event_loop(event);
        server = nullptr;
        // Not 0 when the bus is gone: the unit starts again
        return r < 0 ? failed("event loop", r) : r;
    }

    uint64_t now() override
    {
        timespec t;
        clock_gettime(CLOCK_BOOTTIME, &t);
        return uint64_t(t.tv_sec) * 1000 + t.tv_nsec / 1000000 + 1;
    }

    void notify(const uint8_t *chunk, size_t size) override
    {
        if (!notifying)
            return;
        sd_bus_message *m = nullptr;
        int r = sd_bus_message_new_signal(bus, &m, responsePath, "org.freedesktop.DBus.Properties", "PropertiesChanged");
        if (r >= 0)
            r = sd_bus_message_append(m, "s", characteristicInterface);
        if (r >= 0)
            r = sd_bus_message_open_container(m, 'a', "{sv}");
        if (r >= 0)
            r = sd_bus_message_open_container(m, 'e', "sv");
        if (r >= 0)
            r = sd_bus_message_append(m, "s", "Value");
        if (r >= 0)
            r = sd_bus_message_open_container(m, 'v', "ay");
        if (r >= 0)
            r = sd_bus_message_append_array(m, 'y', chunk, size);
        for (int i = 0; i < 3 && r >= 0; i++)
            r = sd_bus_message_close_container(m);
        if (r >= 0)
            r = sd_bus_message_append(m, "as", 0);
        if (r >= 0)
            r = sd_bus_send(bus, m, nullptr);
        if (r < 0)
            failed("notification", r);
        sd_bus_message_unref(m);
    }

    void runUnit(const char *unit, bool again, std::function<void(int)> done) override
    {
        units[unit] = std::move(done);
        int r = sd_bus_call_method_async(bus, nullptr, systemd, "/org/freedesktop/systemd1", "org.freedesktop.systemd1.Manager", again ? "RestartUnit" : "StartUnit",
                                         onStarted, new UnitCall{this, unit}, "ss", unit, "fail");
        if (r < 0) {
            failed(unit, r);
            unitDone(unit, -1);
        }
    }

private:
    struct UnitCall {
        Daemon *daemon;
        std::string unit;
    };

    static int failed(const char *what, int r)
    {
        fprintf(stderr, "%s: %s\n", what, strerror(-r));
        return 1;
    }

    static std::string text(const sd_bus_error *e)
    {
        return std::string(e->name ? e->name : "") + (e->message ? std::string(" ") + e->message : "");
    }

    // ---- objects ----

    static int uuid(sd_bus *, const char *path, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *)
    {
        std::string p = path;
        return sd_bus_message_append(reply, "s", p == servicePath ? WM_FILES_SERVICE : p == requestPath ? WM_FILES_REQUEST :
                                     p == responsePath ? WM_FILES_RESPONSE : WM_FILES_DATA);
    }

    static int primary(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *)
    {
        return sd_bus_message_append(reply, "b", 1);
    }

    static int serviceOf(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *)
    {
        return sd_bus_message_append(reply, "o", servicePath);
    }

    static int flags(sd_bus *, const char *path, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *)
    {
        std::string p = path;
        if (p == requestPath)
            return sd_bus_message_append(reply, "as", 1, "encrypt-authenticated-write");
        if (p == dataPath)
            return sd_bus_message_append(reply, "as", 2, "write-without-response", "encrypt-authenticated-write");
        return sd_bus_message_append(reply, "as", 2, "encrypt-authenticated-read", "encrypt-authenticated-notify");
    }

    static int noValue(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *)
    {
        return sd_bus_message_append_array(reply, 'y', "", 0);
    }

    // Everybody on the bus can call and send signals to this process; only what comes from these counts
    static bool from(sd_bus_message *m, const std::string &name)
    {
        const char *sender = sd_bus_message_get_sender(m);
        return sender && !name.empty() && name == sender;
    }

    bool fromBluez(sd_bus_message *m) { return from(m, owner); }

    std::string ownerOf(const char *name)
    {
        sd_bus_message *reply = nullptr;
        const char *unique;
        std::string out;
        if (sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetNameOwner",
                               nullptr, &reply, "s", name) >= 0 && sd_bus_message_read(reply, "s", &unique) >= 0)
            out = unique;
        sd_bus_message_unref(reply);
        return out;
    }

    static int refuse(sd_bus_error *e, const char *name)
    {
        return sd_bus_error_set(e, name, "");
    }

    static int onWrite(sd_bus_message *m, void *self, sd_bus_error *e)
    {
        auto d = static_cast<Daemon *>(self);
        if (!d->fromBluez(m))
            return refuse(e, "org.bluez.Error.NotPermitted");
        const void *value;
        size_t n;
        std::string device;
        uint16_t mtu = 0, offset = 0;
        int r = sd_bus_message_read_array(m, 'y', &value, &n);
        if (r < 0 || (r = sd_bus_message_enter_container(m, 'a', "{sv}")) < 0)
            return r;
        while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
            const char *key, *path;
            if ((r = sd_bus_message_read(m, "s", &key)) < 0)
                return r;
            std::string k = key;
            if (k == "device") {
                if ((r = sd_bus_message_read(m, "v", "o", &path)) >= 0)
                    device = path;
            } else if (k == "mtu") {
                r = sd_bus_message_read(m, "v", "q", &mtu);
            } else if (k == "offset") {
                r = sd_bus_message_read(m, "v", "q", &offset);
            } else {
                r = sd_bus_message_skip(m, "v");
            }
            if (r < 0 || (r = sd_bus_message_exit_container(m)) < 0)
                return r;
        }
        if (r < 0)
            return r;
        if (device.empty())
            return refuse(e, "org.bluez.Error.NotPermitted");
        if (offset)
            return refuse(e, "org.bluez.Error.InvalidOffset");
        if (n == 0 || n > WM_CHUNK_MAX)
            return refuse(e, "org.bluez.Error.InvalidValueLength");
        auto bytes = static_cast<const uint8_t *>(value);
        bool isData = std::string(sd_bus_message_get_path(m)) == dataPath;
        bool taken = isData ? d->server->data(device, mtu, bytes, n) : d->server->request(device, mtu, bytes, n);
        d->schedule();
        if (!taken)
            return refuse(e, "org.bluez.Error.NotPermitted");
        return sd_bus_reply_method_return(m, "");
    }

    static int onRead(sd_bus_message *m, void *self, sd_bus_error *e)
    {
        auto d = static_cast<Daemon *>(self);
        if (!d->fromBluez(m))
            return refuse(e, "org.bluez.Error.NotPermitted");
        sd_bus_message *reply = nullptr;
        int r = sd_bus_message_new_method_return(m, &reply);
        if (r >= 0)
            r = sd_bus_message_append_array(reply, 'y', "", 0);
        if (r >= 0)
            r = sd_bus_send(nullptr, reply, nullptr);
        sd_bus_message_unref(reply);
        return r;
    }

    static int onNotify(sd_bus_message *m, void *self, sd_bus_error *e)
    {
        auto d = static_cast<Daemon *>(self);
        if (!d->fromBluez(m))
            return refuse(e, "org.bluez.Error.NotPermitted");
        d->notifying = std::string(sd_bus_message_get_member(m)) == "StartNotify";
        d->server->subscription();
        return sd_bus_reply_method_return(m, "");
    }

    int addObjects()
    {
        // Without SD_BUS_VTABLE_UNPRIVILEGED: root only
        static const sd_bus_vtable service[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_PROPERTY("UUID", "s", uuid, 0, SD_BUS_VTABLE_PROPERTY_CONST),
            SD_BUS_PROPERTY("Primary", "b", primary, 0, SD_BUS_VTABLE_PROPERTY_CONST),
            SD_BUS_VTABLE_END};
        static const sd_bus_vtable written[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_PROPERTY("UUID", "s", uuid, 0, SD_BUS_VTABLE_PROPERTY_CONST),
            SD_BUS_PROPERTY("Service", "o", serviceOf, 0, SD_BUS_VTABLE_PROPERTY_CONST),
            SD_BUS_PROPERTY("Flags", "as", flags, 0, SD_BUS_VTABLE_PROPERTY_CONST),
            SD_BUS_METHOD("WriteValue", "aya{sv}", "", onWrite, 0),
            SD_BUS_VTABLE_END};
        static const sd_bus_vtable notified[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_PROPERTY("UUID", "s", uuid, 0, SD_BUS_VTABLE_PROPERTY_CONST),
            SD_BUS_PROPERTY("Service", "o", serviceOf, 0, SD_BUS_VTABLE_PROPERTY_CONST),
            SD_BUS_PROPERTY("Flags", "as", flags, 0, SD_BUS_VTABLE_PROPERTY_CONST),
            SD_BUS_PROPERTY("Value", "ay", noValue, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
            SD_BUS_METHOD("ReadValue", "a{sv}", "ay", onRead, 0),
            SD_BUS_METHOD("StartNotify", "", "", onNotify, 0),
            SD_BUS_METHOD("StopNotify", "", "", onNotify, 0),
            SD_BUS_VTABLE_END};
        int r = sd_bus_add_object_manager(bus, nullptr, appPath);
        if (r >= 0)
            r = sd_bus_add_object_vtable(bus, nullptr, servicePath, "org.bluez.GattService1", service, this);
        if (r >= 0)
            r = sd_bus_add_object_vtable(bus, nullptr, requestPath, characteristicInterface, written, this);
        if (r >= 0)
            r = sd_bus_add_object_vtable(bus, nullptr, responsePath, characteristicInterface, notified, this);
        if (r >= 0)
            r = sd_bus_add_object_vtable(bus, nullptr, dataPath, characteristicInterface, written, this);
        return r;
    }

    // ---- BlueZ ----

    int addMatches()
    {
        int r = sd_bus_match_signal(bus, nullptr, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameOwnerChanged",
                                    onOwnerChanged, this);
        if (r >= 0)
            r = sd_bus_match_signal(bus, nullptr, bluez, "/", "org.freedesktop.DBus.ObjectManager", "InterfacesAdded", onAdded, this);
        if (r >= 0)
            r = sd_bus_match_signal(bus, nullptr, bluez, "/", "org.freedesktop.DBus.ObjectManager", "InterfacesRemoved", onRemoved, this);
        if (r >= 0)
            r = sd_bus_add_match(bus, nullptr, "type='signal',sender='org.bluez',interface='org.freedesktop.DBus.Properties',"
                                 "member='PropertiesChanged',arg0='org.bluez.Device1'", onDevice, this);
        if (r >= 0)
            r = sd_bus_match_signal(bus, nullptr, systemd, "/org/freedesktop/systemd1", "org.freedesktop.systemd1.Manager", "JobRemoved",
                                    onJobRemoved, this);
        // Before any StartUnit: without it JobRemoved is not sent
        if (r >= 0)
            r = sd_bus_call_method_async(bus, nullptr, systemd, "/org/freedesktop/systemd1", "org.freedesktop.systemd1.Manager", "Subscribe",
                                         onSubscribed, this, "");
        return r;
    }

    static int onSubscribed(sd_bus_message *m, void *, sd_bus_error *)
    {
        if (auto e = sd_bus_message_get_error(m))
            fprintf(stderr, "systemd: %s\n", text(e).c_str());
        return 0;
    }

    void setOwner(const std::string &name)
    {
        if (name == owner)
            return;
        owner = name;
        adapter.clear();
        notifying = false;
        server->disconnected();
        if (!owner.empty())
            findAdapter();
    }

    static int onOwnerChanged(sd_bus_message *m, void *self, sd_bus_error *)
    {
        const char *name, *before, *after;
        auto d = static_cast<Daemon *>(self);
        if (!from(m, "org.freedesktop.DBus") || sd_bus_message_read(m, "sss", &name, &before, &after) < 0)
            return 0;
        if (!strcmp(name, bluez))
            d->setOwner(after);
        else if (!strcmp(name, systemd))
            d->systemdOwner = after;
        return 0;
    }

    void findAdapter()
    {
        int r = sd_bus_call_method_async(bus, nullptr, bluez, "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", onObjects, this, "");
        if (r < 0)
            failed("adapters", r);
    }

    static int onObjects(sd_bus_message *m, void *self, sd_bus_error *)
    {
        auto d = static_cast<Daemon *>(self);
        if (sd_bus_message_get_error(m)) {
            d->registerLater();
            return 0;
        }
        std::string found;
        int r = sd_bus_message_enter_container(m, 'a', "{oa{sa{sv}}}");
        while (r >= 0 && (r = sd_bus_message_enter_container(m, 'e', "oa{sa{sv}}")) > 0) {
            const char *path;
            if ((r = sd_bus_message_read(m, "o", &path)) < 0)
                break;
            bool manager = false;
            if ((r = hasManager(m, manager)) < 0)
                break;
            if (manager && found.empty())
                found = path;
            r = sd_bus_message_exit_container(m);
        }
        if (r >= 0 && !found.empty())
            d->registerAt(found);
        return 0;
    }

    static int hasManager(sd_bus_message *m, bool &manager)
    {
        int r = sd_bus_message_enter_container(m, 'a', "{sa{sv}}");
        while (r >= 0 && (r = sd_bus_message_enter_container(m, 'e', "sa{sv}")) > 0) {
            const char *interface;
            if ((r = sd_bus_message_read(m, "s", &interface)) < 0)
                return r;
            manager = manager || !strcmp(interface, "org.bluez.GattManager1");
            if ((r = sd_bus_message_skip(m, "a{sv}")) < 0)
                return r;
            r = sd_bus_message_exit_container(m);
        }
        return r < 0 ? r : sd_bus_message_exit_container(m);
    }

    static int onAdded(sd_bus_message *m, void *self, sd_bus_error *)
    {
        auto d = static_cast<Daemon *>(self);
        const char *path;
        bool manager = false;
        if (!d->fromBluez(m) || sd_bus_message_read(m, "o", &path) < 0)
            return 0;
        std::string p = path;
        if (hasManager(m, manager) >= 0 && manager)
            d->registerAt(p);
        return 0;
    }

    static int onRemoved(sd_bus_message *m, void *self, sd_bus_error *)
    {
        auto d = static_cast<Daemon *>(self);
        const char *path, *interface;
        if (!d->fromBluez(m) || sd_bus_message_read(m, "o", &path) < 0 || d->adapter != path || sd_bus_message_enter_container(m, 'a', "s") < 0)
            return 0;
        while (sd_bus_message_read(m, "s", &interface) > 0)
            if (!strcmp(interface, "org.bluez.GattManager1")) {
                d->adapter.clear();
                d->notifying = false;
                d->server->disconnected();
            }
        return 0;
    }

    void registerAt(const std::string &path)
    {
        if (!adapter.empty())
            return;
        adapter = path;
        int r = sd_bus_call_method_async(bus, nullptr, bluez, path.c_str(), "org.bluez.GattManager1", "RegisterApplication", onRegistered, this,
                                         "oa{sv}", appPath, 0);
        if (r < 0) {
            failed("registration", r);
            registerLater();
        }
    }

    static int onRegistered(sd_bus_message *m, void *self, sd_bus_error *)
    {
        auto d = static_cast<Daemon *>(self);
        auto e = sd_bus_message_get_error(m);
        if (!e) {
            printf("registered at %s\n", d->adapter.c_str());
            fflush(stdout);
        } else if (!strcmp(e->name, "org.bluez.Error.AlreadyExists")) {
            // Registered, with a reply that came too late
        } else {
            fprintf(stderr, "registration: %s\n", text(e).c_str());
            d->registerLater();
        }
        return 0;
    }

    void registerLater()
    {
        adapter.clear();
        uint64_t t;
        sd_event_now(event, CLOCK_BOOTTIME, &t);
        sd_event_source_set_time(retry, t + retryUsec);
        sd_event_source_set_enabled(retry, SD_EVENT_ONESHOT);
    }

    static int onRetry(sd_event_source *, uint64_t, void *self)
    {
        auto d = static_cast<Daemon *>(self);
        if (!d->owner.empty() && d->adapter.empty())
            d->findAdapter();
        return 0;
    }

    static int onDevice(sd_bus_message *m, void *self, sd_bus_error *)
    {
        auto d = static_cast<Daemon *>(self);
        const char *key;
        if (!d->fromBluez(m) || sd_bus_message_skip(m, "s") < 0 || sd_bus_message_enter_container(m, 'a', "{sv}") < 0)
            return 0;
        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
            int connected = 1;
            if (sd_bus_message_read(m, "s", &key) < 0)
                return 0;
            if (!strcmp(key, "Connected")) {
                if (sd_bus_message_read(m, "v", "b", &connected) < 0)
                    return 0;
                if (!connected) {
                    d->server->disconnected(sd_bus_message_get_path(m));
                    d->schedule();
                }
            } else if (sd_bus_message_skip(m, "v") < 0) {
                return 0;
            }
            if (sd_bus_message_exit_container(m) < 0)
                return 0;
        }
        return 0;
    }

    // ---- units ----

    void unitDone(const std::string &unit, int status)
    {
        auto found = units.find(unit);
        if (found == units.end())
            return;
        auto done = std::move(found->second);
        units.erase(found);
        done(status);
        schedule();
    }

    static int onStarted(sd_bus_message *m, void *call, sd_bus_error *)
    {
        auto c = static_cast<UnitCall *>(call);
        if (auto e = sd_bus_message_get_error(m)) {
            fprintf(stderr, "%s: %s\n", c->unit.c_str(), text(e).c_str());
            // Refused, as at a shutdown; but it may run
            c->daemon->getProperty(c->unit, "org.freedesktop.systemd1.Unit", "ActiveState", onState);
        }
        delete c;
        return 0;
    }

    static int onState(sd_bus_message *m, void *call, sd_bus_error *)
    {
        auto c = static_cast<UnitCall *>(call);
        const char *state = "";
        if (!sd_bus_message_get_error(m) && sd_bus_message_read(m, "v", "s", &state) < 0)
            state = "";
        // While it runs JobRemoved is still to come
        if (strcmp(state, "activating") && strcmp(state, "deactivating"))
            c->daemon->unitDone(c->unit, -1);
        delete c;
        return 0;
    }

    void getProperty(const std::string &unit, const char *interface, const char *property, sd_bus_message_handler_t handler)
    {
        char *path = nullptr;
        auto call = new UnitCall{this, unit};
        if (sd_bus_path_encode("/org/freedesktop/systemd1/unit", unit.c_str(), &path) < 0 ||
            sd_bus_call_method_async(bus, nullptr, systemd, path, "org.freedesktop.DBus.Properties", "Get", handler, call, "ss",
                                     interface, property) < 0) {
            delete call;
            unitDone(unit, -1);
        }
        free(path);
    }

    static int onJobRemoved(sd_bus_message *m, void *self, sd_bus_error *)
    {
        auto d = static_cast<Daemon *>(self);
        uint32_t id;
        const char *job, *unit, *result;
        if (!from(m, d->systemdOwner) || sd_bus_message_read(m, "uoss", &id, &job, &unit, &result) < 0 || !d->units.count(unit))
            return 0;
        if (!strcmp(result, "done")) {
            d->unitDone(unit, 0);
            return 0;
        }
        d->getProperty(unit, "org.freedesktop.systemd1.Service", "ExecMainStatus", onStatus);
        return 0;
    }

    static int onStatus(sd_bus_message *m, void *call, sd_bus_error *)
    {
        auto c = static_cast<UnitCall *>(call);
        int32_t status = -1;
        if (sd_bus_message_get_error(m) || sd_bus_message_read(m, "v", "i", &status) < 0 || status == 0)
            status = -1;
        c->daemon->unitDone(c->unit, status);
        delete c;
        return 0;
    }

    // ---- files and time ----

    static int onFile(sd_event_source *, const inotify_event *e, void *self)
    {
        auto d = static_cast<Daemon *>(self);
        std::string name = e->len ? e->name : "";
        if ((name == "progress" || name == "job" || (e->mask & IN_Q_OVERFLOW)) && d->server) {
            d->server->jobChanged();
            d->schedule();
        }
        return 0;
    }

    static int onTimer(sd_event_source *, uint64_t, void *self)
    {
        auto d = static_cast<Daemon *>(self);
        d->server->tick();
        d->schedule();
        return 0;
    }

    void schedule()
    {
        if (!server)
            return;
        uint64_t next = server->deadline();
        if (next)
            sd_event_source_set_time(timer, next * 1000);
        sd_event_source_set_enabled(timer, next ? SD_EVENT_ONESHOT : SD_EVENT_OFF);
    }

    Config config;
    sd_event *event = nullptr;
    sd_bus *bus = nullptr;
    sd_event_source *timer = nullptr, *retry = nullptr;
    Server *server = nullptr;
    std::string owner, adapter, systemdOwner;
    bool notifying = false;
    std::map<std::string, std::function<void(int)>> units;
};
}

int main(int argc, char **argv)
{
    Config config;
    // For tests: another root, state and runtime directory
    static const option options[] = {{"root", required_argument, nullptr, 'r'}, {"state", required_argument, nullptr, 's'},
                                     {"runtime", required_argument, nullptr, 'u'}, {}};
    for (int o; (o = getopt_long(argc, argv, "", options, nullptr)) != -1;) {
        if (o == 'r')
            config.root = optarg;
        else if (o == 's')
            config.state = optarg;
        else if (o == 'u')
            config.runtime = optarg;
        else
            return 2;
    }
    return Daemon(config).run();
}

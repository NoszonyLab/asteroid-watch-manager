// SPDX-License-Identifier: GPL-3.0-or-later
// The protocol with a phone made of wm_frame and wm_cbor, a clock that stands still and units that end when told
#include "test.h"
#include "server.h"
#include "wm_stream.h"
#include <cstring>
#include <memory>

struct Message {
    uint8_t type;
    uint16_t id;
    std::vector<uint8_t> body;
    wm_value map{};
    int64_t number(const char *key)
    {
        int64_t n = -1;
        CHECK(wm_cbor_read(body.data(), body.size(), &map) && wm_get_int(&map, key, &n));
        return n;
    }
    std::string text(const char *key)
    {
        const char *s;
        size_t n;
        CHECK(wm_cbor_read(body.data(), body.size(), &map));
        return wm_get_text(&map, key, &s, &n) ? std::string(s, n) : "(none)";
    }
    wm_value value(const char *key)
    {
        wm_value v;
        CHECK(wm_cbor_read(body.data(), body.size(), &map) && wm_get(&map, key, &v));
        return v;
    }
    bool has(const char *key)
    {
        wm_value v;
        CHECK(wm_cbor_read(body.data(), body.size(), &map));
        return wm_get(&map, key, &v);
    }
};

struct Phone : Host {
    uint64_t time = 100000000;
    std::vector<Message> in;
    std::vector<std::pair<std::string, std::function<void(int)>>> units;
    std::vector<uint8_t> buffer = std::vector<uint8_t>(WM_HEADER + WM_BODY_TO_PHONE);
    wm_rx rx;
    unsigned mtu = 517;
    std::string device = "/dev/A";
    Server *server = nullptr;
    uint16_t next = 0;

    Phone() { wm_rx_init(&rx, buffer.data(), buffer.size()); }
    uint64_t now() override { return time; }
    void notify(const uint8_t *chunk, size_t size) override
    {
        CHECK(size <= mtu - 3);
        wm_msg m;
        int r = wm_rx_feed(&rx, chunk, size, time, &m);
        CHECK(r >= 0);
        if (r == 1) {
            in.push_back({m.type, m.id, std::vector<uint8_t>(m.body, m.body + m.size)});
            wm_value v;
            CHECK(wm_cbor_read(m.body, m.size, &v));
        }
    }
    void runUnit(const char *unit, bool, std::function<void(int)> done) override { units.push_back({unit, done}); }

    uint16_t send(uint8_t type, const std::function<void(Writer &)> &body)
    {
        uint8_t message[WM_HEADER + WM_BODY_TO_WATCH], chunk[WM_CHUNK_MAX];
        Writer w;
        wm_writer(&w, message + WM_HEADER, WM_BODY_TO_WATCH);
        body(w);
        CHECK(!w.failed);
        wm_header(message, type, ++next, w.len);
        wm_tx tx;
        wm_tx_init(&tx, message, WM_HEADER + w.len);
        while (size_t n = wm_tx_next(&tx, mtu, chunk))
            CHECK(server->request(device, mtu, chunk, n));
        return next;
    }
    Message take()
    {
        CHECK(!in.empty());
        Message m = in.front();
        in.erase(in.begin());
        return m;
    }
    // The answer, which comes at once
    Message ask(uint8_t type, const std::function<void(Writer &)> &body)
    {
        uint16_t id = send(type, body);
        Message m = take();
        EQUAL(m.id, id);
        CHECK(m.type == type + WM_REPLY || m.type == WM_ERROR);
        return m;
    }
    std::string code(uint8_t type, const std::function<void(Writer &)> &body)
    {
        Message m = ask(type, body);
        return m.type == WM_ERROR ? m.text("code") : "ok";
    }
    void data(uint32_t transfer, uint32_t offset, const std::string &bytes)
    {
        std::vector<uint8_t> value(8);
        for (int i = 0; i < 4; i++) {
            value[i] = transfer >> 8 * i;
            value[4 + i] = offset >> 8 * i;
        }
        value.insert(value.end(), bytes.begin(), bytes.end());
        CHECK(server->data(device, mtu, value.data(), value.size()));
    }
    void endUnit(const char *name, int status)
    {
        CHECK(!units.empty());
        auto unit = units.front();
        units.erase(units.begin());
        EQUAL(unit.first, name);
        unit.second(status);
    }
};

static const char jobUnit[] = "watch-package-job.service", wallpaperUnit[] = "watch-wallpaper.service";

static void empty(Writer &w) { wm_put_map(&w, 0); }
static void helloBody(Writer &w)
{
    wm_put_map(&w, 1);
    wm_put_text(&w, "v");
    wm_put_int(&w, 1);
}
static std::function<void(Writer &)> number(const char *key, int64_t n)
{
    return [=](Writer &w) {
        wm_put_map(&w, 1);
        wm_put_text(&w, key);
        wm_put_int(&w, n);
    };
}
static std::function<void(Writer &)> named(const char *key, const std::string &text)
{
    return [=](Writer &w) {
        wm_put_map(&w, 1);
        wm_put_text(&w, key);
        wm_put_textn(&w, text.data(), text.size());
    };
}
static Digest digest(const std::string &s)
{
    Sha256 h;
    h.update(s.data(), s.size());
    return h.finish();
}
static std::function<void(Writer &)> beginBody(const std::string &kind, int64_t size, const Digest &d)
{
    return [=](Writer &w) {
        wm_put_map(&w, 4);
        wm_put_text(&w, "kind");
        wm_put_textn(&w, kind.data(), kind.size());
        wm_put_text(&w, "name");
        wm_put_text(&w, "name");
        wm_put_text(&w, "size");
        wm_put_int(&w, size);
        wm_put_text(&w, "sha256");
        wm_put_bytes(&w, d.data(), d.size());
    };
}
static std::function<void(Writer &)> shaBody(const Digest &d)
{
    return [=](Writer &w) {
        wm_put_map(&w, 1);
        wm_put_text(&w, "sha256");
        wm_put_bytes(&w, d.data(), d.size());
    };
}

struct Setup {
    Temporary t;
    Phone phone;
    Config config;
    std::unique_ptr<Server> server;

    Setup()
    {
        config.root = t.path + "/root";
        config.state = t.path + "/state";
        config.runtime = t.path + "/run";
        mkdir(config.state.c_str(), 0700);
        mkdir(config.runtime.c_str(), 0700);
        put(config.root + "/etc/opkg/arch.conf", "arch all 1\narch armv7vehf-neon 41\n");
        put(config.root + "/var/lib/opkg/status",
            "Package: libc6\nVersion: 2\nStatus: install ok installed\n\nPackage: app\nVersion: 1\nDepends: libc6\nStatus: install ok installed\n\n"
            "Package: needed\nVersion: 1\nStatus: install ok installed\n\nPackage: user\nVersion: 1\nDepends: needed\nStatus: install ok installed\n\n"
            "Package: base\nVersion: 1\nEssential: yes\nStatus: install ok installed\n");
        for (auto name : {"app", "needed", "base"}) {
            put(config.root + "/var/lib/opkg/info/" + name + ".list", std::string("/usr/share/applications/") + name + ".desktop\t0100644\n");
            put(config.root + "/usr/share/applications/" + name + ".desktop", std::string("[Desktop Entry]\nName=The ") + name + "\n");
        }
        put(config.root + "/sys/class/graphics/fb0/modes", "U:450x450p-30\n");
        battery(80, "Discharging");
        start();
    }
    void battery(int level, const char *state)
    {
        put(config.root + "/sys/class/power_supply/battery/type", "Battery\n");
        put(config.root + "/sys/class/power_supply/battery/capacity", std::to_string(level) + "\n");
        put(config.root + "/sys/class/power_supply/battery/status", std::string(state) + "\n");
    }
    void start()
    {
        phone.units.clear();
        server = std::make_unique<Server>(phone, config);
        phone.server = server.get();
    }
    void hello() { EQUAL(phone.code(WM_HELLO, helloBody), "ok"); }
    // The whole file, without looking at ACKs
    uint32_t upload(const std::string &kind, const std::string &content)
    {
        auto m = phone.ask(WM_BEGIN, beginBody(kind, content.size(), digest(content)));
        EQUAL(m.type, WM_BEGIN + WM_REPLY);
        uint32_t id = m.number("transfer");
        for (size_t at = m.number("offset"); at < content.size(); at += 504)
            phone.data(id, at, content.substr(at, 504));
        phone.in.clear();
        return id;
    }
    std::string package(const std::string &control)
    {
        makeIpk(t.path + "/x.ipk", control, 3000);
        return get(t.path + "/x.ipk");
    }
};

static void testSession()
{
    Setup s;
    EQUAL(s.phone.code(WM_LIST, empty), "hello");
    auto m = s.phone.ask(WM_HELLO, helloBody);
    EQUAL(m.number("v"), 1);
    EQUAL(m.number("max_package"), 64 << 20);
    EQUAL(m.value("screen").count, 2u);
    EQUAL(m.value("arch").count, 2u);
    CHECK(!m.has("job") && !m.has("result"));
    EQUAL(s.phone.code(WM_HELLO, number("v", 0)), "version");
    EQUAL(s.phone.code(WM_HELLO, number("v", 9)), "ok");
    EQUAL(s.phone.code(WM_HELLO, empty), "bad_request");
    EQUAL(s.phone.code(0x3f, empty), "unknown_type");
    EQUAL(s.phone.code(0x02, empty), "unknown_type");
    // Not from a phone: replies, events
    for (uint8_t type : {0x40, 0x81, 0xff, 0x00})
        s.phone.send(type, empty);
    CHECK(s.phone.in.empty());
    // Another phone
    s.phone.device = "/dev/B";
    uint8_t chunk[] = {0x80, 4, 0, 1, 1, 0, 0xa1, 0x61, 0x76, 1};
    CHECK(!s.server->request("/dev/B", 23, chunk, sizeof(chunk)) && !s.server->data("/dev/B", 23, chunk, sizeof(chunk)));
    s.phone.time += 31000;
    EQUAL(s.phone.code(WM_LIST, empty), "hello");
    s.server->disconnected("/dev/A");
    s.hello();
    s.server->disconnected("/dev/B");
    EQUAL(s.phone.code(WM_LIST, empty), "hello");
    s.hello();
    s.server->subscription();
    EQUAL(s.phone.code(WM_LIST, empty), "hello");
    // The smallest MTU
    s.phone.mtu = 23;
    s.hello();
    EQUAL(s.phone.code(WM_LIST, empty), "ok");
}

static void testTransfer()
{
    Setup s;
    std::string content;
    for (int i = 0; i < 20000; i++)
        content += char(i * 7 + i / 256);
    auto begin = beginBody("package", content.size(), digest(content));
    s.hello();
    EQUAL(s.phone.code(WM_BEGIN, beginBody("other", 1, digest(""))), "bad_request");
    EQUAL(s.phone.code(WM_BEGIN, beginBody("package", 0, digest(""))), "bad_request");
    EQUAL(s.phone.code(WM_BEGIN, beginBody("package", (64 << 20) + 1, digest(""))), "too_large");
    EQUAL(s.phone.code(WM_BEGIN, beginBody("wallpaper", (8 << 20) + 1, digest(""))), "too_large");
    EQUAL(s.phone.code(WM_BEGIN, beginBody("package", INT64_MIN, digest(""))), "bad_request");
    EQUAL(s.phone.code(WM_STATUS, number("transfer", 1)), "not_found");
    auto m = s.phone.ask(WM_BEGIN, begin);
    uint32_t id = m.number("transfer");
    EQUAL(m.number("offset"), 0);
    EQUAL(m.number("window"), 16384);
    for (int i = 0; i < 8; i++)
        s.phone.data(id, i * 500, content.substr(i * 500, 500));
    CHECK(s.phone.in.empty());
    s.phone.data(id, 4000, content.substr(4000, 500));
    auto ack = s.phone.take();
    EQUAL(ack.type, WM_ACK);
    EQUAL(ack.id, 0);
    EQUAL(ack.number("offset"), 4500);
    CHECK(!ack.has("gap"));
    // Others and what is beyond the end
    s.phone.data(id + 1, 4500, "x");
    s.phone.data(id, 20000, "x");
    s.phone.data(id, 19999, "xx");
    s.phone.data(id, UINT32_MAX, "xx");
    CHECK(s.phone.in.empty());
    // A gap: at once, then after a second, not more often, and not for ever
    s.phone.data(id, 5000, "xx");
    s.phone.data(id, 5002, "xx");
    ack = s.phone.take();
    CHECK(ack.number("offset") == 4500 && ack.has("gap") && s.phone.in.empty());
    EQUAL(s.server->deadline(), s.phone.time + 1000);
    s.server->tick();
    CHECK(s.phone.in.empty());
    for (int i = 0; i < 20; i++) {
        s.phone.time += 1000;
        s.server->tick();
    }
    EQUAL(s.phone.in.size(), 5u);
    s.phone.in.clear();
    // Old data
    s.phone.data(id, 0, "xx");
    s.phone.data(id, 0, "xx");
    EQUAL(s.phone.in.size(), 1u);
    EQUAL(s.phone.take().number("offset"), 4500);
    s.phone.time += 1000;
    s.phone.data(id, 4000, content.substr(4000, 504));
    EQUAL(s.phone.take().number("offset"), 4500);
    EQUAL(s.phone.ask(WM_STATUS, number("transfer", id)).number("offset"), 4500);
    EQUAL(s.phone.ask(WM_END, number("transfer", id)).text("code"), "incomplete");
    // Disconnected; the daemon restarts; goes on
    s.server->disconnected("/dev/A");
    s.start();
    s.hello();
    EQUAL(s.phone.code(WM_STATUS, number("transfer", id)), "not_found");
    m = s.phone.ask(WM_BEGIN, begin);
    EQUAL(m.number("offset"), 4500);
    id = m.number("transfer");
    for (size_t at = 4500; at < content.size(); at += 504)
        s.phone.data(id, at, content.substr(at, 504));
    CHECK(s.phone.in.size() == 4);
    EQUAL(s.phone.in.back().number("offset"), 20000);
    s.phone.in.clear();
    // For a phone that lost the last ACK
    s.phone.data(id, 0, "x");
    EQUAL(s.phone.take().number("offset"), 20000);
    EQUAL(s.phone.code(WM_END, number("transfer", id)), "ok");
    s.phone.time += 1000;
    s.phone.data(id, 0, "x");
    CHECK(s.phone.in.empty());
    EQUAL(s.phone.code(WM_END, number("transfer", id)), "ok");
    EQUAL(s.phone.ask(WM_BEGIN, begin).number("offset"), 20000);
    // Not a package after all
    EQUAL(s.phone.code(WM_INSTALL, shaBody(digest(content))), "bad_file");
    EQUAL(s.phone.code(WM_INSTALL, shaBody(digest("x"))), "not_found");
    // Forgotten after 10 minutes
    CHECK(s.server->deadline() > s.phone.time && s.server->deadline() <= s.phone.time + 600000);
    s.phone.time += 600000;
    s.server->tick();
    EQUAL(s.phone.code(WM_INSTALL, shaBody(digest(content))), "not_found");
    CHECK(!s.server->deadline() && access((s.config.state + "/data").c_str(), F_OK) < 0);
    // Wrong content, abort
    m = s.phone.ask(WM_BEGIN, beginBody("package", 3, digest("abc")));
    s.phone.data(m.number("transfer"), 0, "abd");
    s.phone.in.clear();
    EQUAL(s.phone.code(WM_END, number("transfer", m.number("transfer"))), "bad_checksum");
    CHECK(access((s.config.state + "/data").c_str(), F_OK) < 0);
    m = s.phone.ask(WM_BEGIN, beginBody("package", 3, digest("abc")));
    EQUAL(s.phone.code(WM_ABORT, number("transfer", m.number("transfer"))), "ok");
    EQUAL(s.phone.code(WM_ABORT, number("transfer", m.number("transfer"))), "ok");
    // Busy with a file that is coming
    m = s.phone.ask(WM_BEGIN, beginBody("package", 3, digest("abc")));
    s.phone.data(m.number("transfer"), 0, "a");
    EQUAL(s.phone.code(WM_BEGIN, beginBody("package", 3, digest("xyz"))), "busy");
    s.phone.time += 10000;
    EQUAL(s.phone.code(WM_BEGIN, beginBody("package", 3, digest("xyz"))), "ok");
}

static void testWallpaper()
{
    Setup s;
    s.hello();
    std::string picture = "\xff\xd8\xff" + std::string(1000, 'p');
    uint32_t id = s.upload("wallpaper", picture);
    uint16_t first = s.phone.send(WM_END, number("transfer", id));
    uint16_t second = s.phone.send(WM_END, number("transfer", id));
    CHECK(s.phone.in.empty());
    auto d = digest(picture);
    std::string name = "phone-" + hex(d.data(), 6) + ".jpg";
    EQUAL(get(s.config.runtime + "/wallpaper"), "NAME=" + name + "\n");
    EQUAL(get(s.config.state + "/data"), picture);
    EQUAL(s.phone.code(WM_BEGIN, beginBody("package", 3, digest("abc"))), "busy");
    EQUAL(s.phone.code(WM_ABORT, number("transfer", id)), "busy");
    s.phone.endUnit(wallpaperUnit, 0);
    EQUAL(s.phone.in.size(), 2u);
    for (auto waiter : {first, second}) {
        auto m = s.phone.take();
        EQUAL(m.id, waiter);
        EQUAL(m.text("id"), "user/" + name);
    }
    // Again: nothing is saved twice
    EQUAL(s.phone.ask(WM_END, number("transfer", id)).text("id"), "user/" + name);
    CHECK(s.phone.units.empty());
    EQUAL(s.phone.ask(WM_BEGIN, beginBody("wallpaper", picture.size(), d)).number("offset"), int64_t(picture.size()));
    // Cannot be saved
    picture = "\x89PNG\r\n\x1a\nxxxx";
    id = s.upload("wallpaper", picture);
    s.phone.send(WM_END, number("transfer", id));
    s.phone.endUnit(wallpaperUnit, wallpaperNoSpace);
    EQUAL(s.phone.take().text("code"), "no_space");
    s.phone.send(WM_END, number("transfer", id));
    s.phone.endUnit(wallpaperUnit, -1);
    EQUAL(s.phone.take().text("code"), "io");
    // The phone is gone before it is saved
    s.phone.send(WM_END, number("transfer", id));
    s.server->disconnected("/dev/A");
    s.phone.endUnit(wallpaperUnit, 0);
    CHECK(s.phone.in.empty());
    s.hello();
    id = s.upload("wallpaper", "<svg>not a picture that is taken</svg>");
    EQUAL(s.phone.code(WM_END, number("transfer", id)), "bad_file");
    EQUAL(s.phone.code(WM_END, number("transfer", id)), "not_found");
    id = s.upload("wallpaper", "\xff\xd8\xff");
    EQUAL(s.phone.code(WM_END, number("transfer", id)), "bad_file");
}

static void testPackages()
{
    Setup s;
    s.hello();
    auto m = s.phone.ask(WM_LIST, empty);
    EQUAL(m.value("packages").count, 3u);
    auto packages = m.value("packages");
    auto it = wm_iter(&packages);
    wm_value key, app;
    const char *text;
    size_t n;
    bool removable;
    CHECK(wm_next(&it, &key, &app) && wm_get_text(&app, "title", &text, &n) && std::string(text, n) == "The app");
    CHECK(wm_get_bool(&app, "removable", &removable) && removable);
    EQUAL(s.phone.ask(WM_LIST, named("after", "app")).value("packages").count, 2u);
    EQUAL(s.phone.ask(WM_LIST, named("after", "zzz")).value("packages").count, 0u);
    EQUAL(s.phone.code(WM_LIST, number("after", 1)), "bad_request");

    std::string good = s.package("Package: new\nVersion: 1:2.0\nArchitecture: armv7vehf-neon\nDepends: libc6\n");
    auto install = [&](const std::string &file) {
        uint32_t id = s.upload("package", file);
        EQUAL(s.phone.code(WM_END, number("transfer", id)), "ok");
        return s.phone.ask(WM_INSTALL, shaBody(digest(file)));
    };
    m = install(s.package("Package: new\nVersion: 1\nArchitecture: x86_64\n"));
    CHECK(m.text("code") == "wrong_arch" && m.text("arch") == "x86_64");
    m = install(s.package("Package: new\nVersion: 1\nArchitecture: all\nDepends: libc6, nosuch\n"));
    CHECK(m.text("code") == "missing_dependency" && m.value("names").count == 1);
    s.battery(14, "Discharging");
    m = install(good);
    CHECK(m.text("code") == "low_battery" && m.number("level") == 14 && m.number("min") == 15);
    EQUAL(s.phone.code(WM_REMOVE, named("name", "app")), "low_battery");
    // It stays for another try, and on the charger it is enough
    s.battery(3, "Charging");
    uint32_t job;
    {
        auto r = s.phone.ask(WM_INSTALL, shaBody(digest(good)));
        EQUAL(r.type, WM_INSTALL + WM_REPLY);
        job = r.number("job");
    }
    s.battery(80, "Discharging");
    EQUAL(get(s.config.state + "/job.ipk"), good);
    CHECK(get(s.config.state + "/job").find("name=new\n") != std::string::npos);
    // While it runs
    m = s.phone.ask(WM_INSTALL, shaBody(digest(good)));
    CHECK(m.text("code") == "busy" && m.value("job").type == WM_MAP);
    EQUAL(s.phone.code(WM_REMOVE, named("name", "app")), "busy");
    s.server->jobChanged();
    CHECK(s.phone.in.empty());
    writeRecord(s.config.state + "/progress", {{"stage", "unpack"}});
    s.server->jobChanged();
    s.server->jobChanged();
    EQUAL(s.phone.in.size(), 1u);
    m = s.phone.take();
    CHECK(m.type == WM_PROGRESS && m.text("stage") == "unpack" && m.text("op") == "install" && m.text("name") == "new" && m.number("job") == job);
    // Another file meanwhile
    s.upload("wallpaper", "\xff\xd8\xff" + std::string(600, 'x'));
    EQUAL(get(s.config.state + "/job.ipk"), good);
    // The job's end comes to a HELLO before anybody has noticed it
    CHECK(s.phone.ask(WM_HELLO, helloBody).has("job"));
    // The phone goes, the job ends, and the result waits, also over a restart
    s.server->disconnected("/dev/A");
    CHECK(writeResult(s.config.state, {{job, true, "new", "1:2.0"}, {}}));
    clearJob(s.config.state);
    {
        auto done = s.phone.ask(WM_HELLO, helloBody);
        CHECK(done.has("result") && !done.has("job"));
        s.server->disconnected("/dev/A");
    }
    s.server->jobChanged();
    s.phone.endUnit(jobUnit, 0);
    CHECK(s.phone.in.empty() && s.phone.units.empty());
    for (int i = 0; i < 2; i++) {
        m = s.phone.ask(WM_HELLO, helloBody);
        CHECK(m.has("result") && !m.has("job"));
        s.start();
    }
    s.hello();
    EQUAL(s.phone.code(WM_RESULT_ACK, number("job", job + 1)), "ok");
    CHECK(s.phone.ask(WM_HELLO, helloBody).has("result"));
    EQUAL(s.phone.code(WM_RESULT_ACK, number("job", job)), "ok");
    CHECK(!s.phone.ask(WM_HELLO, helloBody).has("result"));

    EQUAL(s.phone.code(WM_REMOVE, named("name", "nosuch")), "not_found");
    EQUAL(s.phone.code(WM_REMOVE, named("name", "libc6")), "not_found");
    EQUAL(s.phone.code(WM_REMOVE, named("name", "*")), "not_found");
    EQUAL(s.phone.code(WM_REMOVE, named("name", "base")), "not_removable");
    EQUAL(s.phone.code(WM_REMOVE, empty), "bad_request");
    m = s.phone.ask(WM_REMOVE, named("name", "needed"));
    CHECK(m.text("code") == "has_dependants" && m.value("names").count == 1);
    m = s.phone.ask(WM_REMOVE, named("name", "app"));
    job = m.number("job");
    Error failed("opkg");
    failed.numbers = {{"exit", 255}};
    failed.texts = {{"log", "it\nfailed \xff"}};
    CHECK(writeResult(s.config.state, {{job, false, "app", ""}, failed}));
    clearJob(s.config.state);
    s.server->jobChanged();
    m = s.phone.take();
    CHECK(m.type == WM_RESULT && m.number("job") == job);
    auto e = m.value("error");
    CHECK(wm_get_text(&e, "log", &text, &n) && std::string(text, n) == "it\nfailed ?");
    s.phone.endUnit(jobUnit, 0);
    CHECK(s.phone.in.empty() && s.phone.units.empty());
    // With feeds opkg may know what is missing
    put(s.config.root + "/var/lib/opkg/lists/feed", "");
    EQUAL(install(s.package("Package: new\nVersion: 1\nArchitecture: all\nDepends: nosuch\n")).type, WM_INSTALL + WM_REPLY);
}

static void testInterrupted()
{
    Setup s;
    s.hello();
    uint32_t job = s.phone.ask(WM_REMOVE, named("name", "app")).number("job");
    // The daemon restarts and waits for the same unit
    s.start();
    EQUAL(s.phone.units.size(), 1u);
    CHECK(s.phone.ask(WM_HELLO, helloBody).has("job"));
    // The unit ends without a result: once more, to find out; then it is given up
    s.phone.endUnit(jobUnit, 1);
    EQUAL(s.phone.units.size(), 1u);
    s.phone.endUnit(jobUnit, -1);
    auto m = s.phone.take();
    CHECK(m.type == WM_RESULT && m.number("job") == job);
    CHECK(s.phone.units.empty() && access((s.config.state + "/job").c_str(), F_OK) < 0);
    EQUAL(s.phone.code(WM_REMOVE, named("name", "app")), "ok");
    // A job that says nothing
    put(s.config.state + "/job", "id=x");
    s.start();
    CHECK(s.phone.units.empty() && access((s.config.state + "/job").c_str(), F_OK) < 0);
}

static void testGarbage()
{
    Setup s;
    unsigned seed = 1;
    for (int i = 0; i < 20000; i++) {
        uint8_t chunk[64];
        for (auto &b : chunk)
            b = rand_r(&seed);
        s.server->request("/dev/A", 23, chunk, 1 + rand_r(&seed) % 64);
        s.server->data("/dev/A", 23, chunk, 1 + rand_r(&seed) % 64);
        if (i % 100 == 0)
            wm_rx_reset(&s.phone.rx);
        s.phone.in.clear();
    }
    s.server->subscription();
    s.hello();
}

// A computer on a stream: the parts of Phone that make messages, with a client of its own
struct Desk : Phone {
    Setup &s;
    Client client;
    explicit Desk(Setup &setup)
        : s(setup), client(Client::Computer, [this](const uint8_t *chunk, size_t n) { notify(chunk, n); })
    {
        mtu = WM_STREAM_MTU;
        time = s.phone.time;
        s.server->attach(client);
    }
    ~Desk() { s.server->detach(client); }
    uint16_t send(uint8_t type, const std::function<void(Writer &)> &body, uint16_t id)
    {
        uint8_t message[WM_HEADER + WM_BODY_TO_WATCH], chunk[WM_CHUNK_MAX];
        Writer w;
        wm_writer(&w, message + WM_HEADER, WM_BODY_TO_WATCH);
        body(w);
        wm_header(message, type, id, w.len);
        wm_tx tx;
        wm_tx_init(&tx, message, WM_HEADER + w.len);
        while (size_t n = wm_tx_next(&tx, mtu, chunk))
            s.server->request(client, chunk, n);
        return id;
    }
    Message ask(uint8_t type, const std::function<void(Writer &)> &body, uint16_t id = 1)
    {
        send(type, body, id);
        Message m = take();
        EQUAL(m.id, id);
        return m;
    }
    std::string code(uint8_t type, const std::function<void(Writer &)> &body)
    {
        Message m = ask(type, body);
        return m.type == WM_ERROR ? m.text("code") : "ok";
    }
    void data(uint32_t transfer, uint32_t offset, const std::string &bytes)
    {
        std::vector<uint8_t> value(8);
        for (int i = 0; i < 4; i++) {
            value[i] = transfer >> 8 * i;
            value[4 + i] = offset >> 8 * i;
        }
        value.insert(value.end(), bytes.begin(), bytes.end());
        s.server->data(client, value.data(), value.size());
    }
};

static void testClients()
{
    Setup s;
    s.hello();
    Desk a(s), b(s);

    // Sessions of their own, also with the same ids
    EQUAL(a.code(WM_LIST, empty), "hello");
    EQUAL(a.code(WM_HELLO, helloBody), "ok");
    EQUAL(b.code(WM_LIST, empty), "hello");
    EQUAL(b.code(WM_HELLO, helloBody), "ok");
    EQUAL(s.phone.code(WM_LIST, empty), "ok");
    CHECK(a.in.empty() && b.in.empty() && s.phone.in.empty());

    // A message of one is not mixed with that of another
    const uint8_t torn[] = {0x80, 4, 0, WM_HELLO, 9, 0, 0xa1};
    s.server->request(a.client, torn, sizeof(torn));
    EQUAL(b.code(WM_LIST, empty), "ok");
    const uint8_t rest[] = {0x01, 0x61, 'v', 1};
    s.server->request(a.client, rest, sizeof(rest));
    auto m = a.take();
    CHECK(m.type == WM_HELLO + WM_REPLY && m.id == 9);

    // One transfer, of who began it
    std::string content(40000, 'c');
    auto begun = a.ask(WM_BEGIN, beginBody("package", content.size(), digest(content)));
    EQUAL(begun.number("window"), 65536);
    EQUAL(begun.number("ack"), 16384);
    uint32_t id = begun.number("transfer");
    a.data(id, 0, content.substr(0, 504));
    for (auto kind : {"package", "wallpaper"})
        EQUAL(s.phone.code(WM_BEGIN, beginBody(kind, content.size(), digest(content))), "busy");
    EQUAL(b.code(WM_STATUS, number("transfer", id)), "not_found");
    EQUAL(b.code(WM_END, number("transfer", id)), "not_found");
    EQUAL(s.phone.code(WM_ABORT, number("transfer", id)), "ok");
    b.data(id, 504, content.substr(504, 504));
    s.phone.data(id, 504, content.substr(504, 504));
    EQUAL(a.ask(WM_STATUS, number("transfer", id)).number("offset"), 504);
    // The session of another ends, the transfer does not
    s.server->disconnected("/dev/A");
    s.hello();
    EQUAL(b.code(WM_HELLO, helloBody), "ok");
    for (size_t at = 504; at < content.size(); at += 504)
        a.data(id, at, content.substr(at, 504));
    CHECK(b.in.empty() && s.phone.in.empty());
    EQUAL(a.in.size(), 3u); // ACKs: 16384, 32768, all
    EQUAL(a.in.back().type, WM_ACK);
    EQUAL(a.in.back().number("offset"), 40000);
    a.in.clear();
    EQUAL(a.code(WM_END, number("transfer", id)), "ok");

    // Nor is one that waits for INSTALL taken away at once
    EQUAL(s.phone.code(WM_BEGIN, beginBody("package", 9, digest("9"))), "busy");
    s.phone.time += 10001;
    // A phone that is away from its file for a while
    auto phoneFile = s.phone.ask(WM_BEGIN, beginBody("package", content.size(), digest(content + "2")));
    uint32_t phoneId = phoneFile.number("transfer");
    EQUAL(phoneFile.number("window"), 16384);
    s.phone.data(phoneId, 0, content.substr(0, 504));
    s.phone.data(phoneId, 1008, content.substr(0, 504));
    EQUAL(s.phone.take().type, WM_ACK); // the gap
    EQUAL(a.code(WM_BEGIN, beginBody("package", 100, digest("x"))), "busy");
    s.server->disconnected("/dev/A");
    EQUAL(a.code(WM_BEGIN, beginBody("package", 100, digest("x"))), "busy");
    s.phone.time += 10001;
    s.server->tick();
    EQUAL(a.code(WM_BEGIN, beginBody("package", 100, digest("x"))), "ok");
    s.hello();
    EQUAL(s.phone.code(WM_STATUS, number("transfer", phoneId)), "not_found");
    CHECK(s.phone.in.empty());
}

static void testClientGoes()
{
    Setup s;
    s.hello();
    std::string png = std::string("\x89PNG\r\n\x1a\n") + std::string(1000, 'p');
    {
        auto gone = std::make_unique<Desk>(s);
        EQUAL(gone->code(WM_HELLO, helloBody), "ok");
        uint32_t id = gone->ask(WM_BEGIN, beginBody("wallpaper", png.size(), digest(png))).number("transfer");
        gone->data(id, 0, png.substr(0, 504));
        gone.reset();
        // Goes on at another, at once
        Desk again(s);
        EQUAL(again.code(WM_HELLO, helloBody), "ok");
        auto m = again.ask(WM_BEGIN, beginBody("wallpaper", png.size(), digest(png)));
        EQUAL(m.number("offset"), 504);
        id = m.number("transfer");
        again.data(id, 504, png.substr(504));
        again.in.clear();
        // Two wait for the wallpaper, and only one is there when it is saved
        again.send(WM_END, number("transfer", id), 7);
        again.send(WM_END, number("transfer", id), 8);
        CHECK(again.in.empty());
    }
    s.phone.endUnit(wallpaperUnit, 0);
    CHECK(s.phone.in.empty());
    s.phone.time += 600001;
    s.server->tick();
    EQUAL(get(s.config.state + "/data"), "(none)");
}

static void testClientJobs()
{
    Setup s;
    s.hello();
    Desk a(s), b(s);
    EQUAL(a.code(WM_HELLO, helloBody), "ok");
    auto job = a.ask(WM_REMOVE, named("name", "app")).number("job");
    EQUAL(s.phone.code(WM_REMOVE, named("name", "app")), "busy");
    put(s.config.state + "/progress", "stage=remove\n");
    s.server->jobChanged();
    for (Phone *p : {static_cast<Phone *>(&a), &s.phone}) {
        auto m = p->take();
        CHECK(m.type == WM_PROGRESS && m.number("job") == job);
    }
    // In a session from here on
    auto hello = b.ask(WM_HELLO, helloBody);
    CHECK(hello.has("job") && !hello.has("result"));
    Job ended;
    CHECK(readJob(s.config.state, ended) && ended.computer);
    CHECK(writeResult(s.config.state, Result{ended, {}}));
    clearJob(s.config.state);
    // It is there before the unit ends, and is told once
    EQUAL(b.ask(WM_HELLO, helloBody).value("result").count, 4u);
    s.phone.endUnit(jobUnit, 0);
    for (Phone *p : {static_cast<Phone *>(&a), &s.phone}) {
        auto m = p->take();
        CHECK(m.type == WM_RESULT && m.number("job") == job);
    }
    CHECK(a.in.empty() && b.in.empty() && s.phone.in.empty());
    EQUAL(b.code(WM_RESULT_ACK, number("job", job + 1)), "ok");
    // It waits for a computer, whatever the phone says
    CHECK(!s.phone.ask(WM_HELLO, helloBody).has("result"));
    EQUAL(s.phone.code(WM_RESULT_ACK, number("job", job)), "ok");
    CHECK(b.ask(WM_HELLO, helloBody).has("result"));
    s.start();
    s.server->attach(a.client);
    EQUAL(a.code(WM_HELLO, helloBody), "ok");
    EQUAL(a.code(WM_RESULT_ACK, number("job", job)), "ok");
    CHECK(!a.ask(WM_HELLO, helloBody).has("result"));
    // And that of the phone for the phone
    s.server->attach(b.client);
    s.hello();
    job = s.phone.ask(WM_REMOVE, named("name", "app")).number("job");
    CHECK(readJob(s.config.state, ended) && !ended.computer);
    CHECK(writeResult(s.config.state, Result{ended, {}}));
    clearJob(s.config.state);
    s.phone.endUnit(jobUnit, 0);
    s.phone.in.clear();
    a.in.clear();
    CHECK(!a.ask(WM_HELLO, helloBody).has("result"));
    EQUAL(a.code(WM_RESULT_ACK, number("job", job)), "ok");
    CHECK(s.phone.ask(WM_HELLO, helloBody).has("result"));
}

int main()
{
    testSession();
    testTransfer();
    testWallpaper();
    testPackages();
    testInterrupted();
    testGarbage();
    testClients();
    testClientGoes();
    testClientJobs();
    puts("server: ok");
}

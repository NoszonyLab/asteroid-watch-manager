// SPDX-License-Identifier: GPL-3.0-or-later
// SHA-256, records, the list of packages, packages, the store
#include "test.h"
#include "ipk.h"
#include "jobs.h"
#include "sha256.h"
#include "store.h"
#include <cstring>

static std::string sha(const std::string &s, size_t piece)
{
    Sha256 h;
    for (size_t i = 0; i < s.size(); i += piece)
        h.update(s.data() + i, std::min(piece, s.size() - i));
    auto d = h.finish();
    return hex(d.data(), d.size());
}

static Digest digest(const std::string &s)
{
    Sha256 h;
    h.update(s.data(), s.size());
    return h.finish();
}

static void testSha()
{
    EQUAL(sha("", 1), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    EQUAL(sha("abc", 3), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    EQUAL(sha("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 7),
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    for (size_t piece : {1, 63, 64, 65, 1000, 1000000})
        EQUAL(sha(std::string(1000000, 'a'), piece), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    for (size_t n = 0; n < 200; n++)
        EQUAL(sha(std::string(n, 'q'), 1), sha(std::string(n, 'q'), 200));
}

static void testText()
{
    Record r{{"a", "one\ntwo\\n"}, {"b", ""}, {"c", "x=y"}};
    CHECK(recordFrom(recordText(r)) == r);
    uint64_t n;
    CHECK(parseNumber("18446744073709551615", n) && n == UINT64_MAX);
    CHECK(!parseNumber("18446744073709551616", n) && !parseNumber("", n) && !parseNumber("-1", n) && !parseNumber("11", n, 10));
    EQUAL(cleanText("zażółć", 100), "zażółć");
    EQUAL(cleanText("zażółć", 3), "za");
    EQUAL(cleanText(std::string("a\0b\xff\xc0\x80\xed\xa0\x80", 9), 100), "a?b??????");
    EQUAL(cleanText("\xe2\x82", 100), "??");
    uint8_t b[2];
    CHECK(unhex("0aff", b, 2) && b[0] == 10 && b[1] == 255 && !unhex("0aFF", b, 2) && !unhex("0a", b, 2));
    Temporary t;
    CHECK(writeFile(t.path + "/f", "x") && writeFile(t.path + "/f", "yy"));
    EQUAL(get(t.path + "/f"), "yy");
    std::string s;
    CHECK(!readFile(t.path + "/f", s, 1) && readFile(t.path + "/f", s, 2));
}

static const char status[] =
    "Package: libc6\nVersion: 2.43\nProvides: rtld(GNU_HASH), libc\nStatus: install ok installed\nArchitecture: armv7vehf-neon\n\n"
    "Package: app\nVersion: 1:1.0-r0\nDepends: libc6 (>= 2.0), qt\nStatus: install ok installed\nInstalled-Size: 1234\n\n"
    "Package: qtbase\nVersion: 6\nProvides: qt\nDepends: libc\nStatus: install user installed\n\n"
    "Package: plugin\nVersion: 1\nDepends: app\n | other, libc6\nStatus: install ok unpacked\n\n"
    "Package: gone\nVersion: 1\nDepends: app\nStatus: deinstall ok not-installed\n\n"
    "Package: base\nVersion: 1\nEssential: yes\nStatus: install ok installed\n";

static void testDb()
{
    Temporary t;
    OpkgDb db(t.path);
    CHECK(!db.load());
    put(t.path + "/var/lib/opkg/status", status);
    put(t.path + "/var/lib/opkg/info/app.list",
        "/usr/share/applications\t040755\n/usr/share/applications/app.desktop\t0100644\n/usr/share/applications/x/y.desktop\t0100644\n");
    put(t.path + "/var/lib/opkg/info/plugin.list", "/usr/share/applications/p.desktop\t0100644\n");
    put(t.path + "/var/lib/opkg/info/base.list", "/usr/share/applications/b.desktop\t0100644\n");
    put(t.path + "/var/lib/opkg/info/libc6.list", "/usr/lib/x.desktop\t0100644\n");
    put(t.path + "/usr/share/applications/app.desktop", "[Desktop Entry]\nName = Aplikacja ż\nName[pl]=x\nIcon=ios-app\n[Other]\nName=y\n");
    put(t.path + "/etc/opkg/arch.conf", "arch all 1\n#arch no 2\narch   armv7vehf-neon 41\n");
    put(t.path + "/etc/opkg/opkg.conf", "dest root /\n");
    CHECK(db.load());
    EQUAL(db.all().size(), 6u);
    CHECK(db.dependants("app") == std::vector<std::string>{"plugin"});
    CHECK(db.dependants("qtbase") == std::vector<std::string>{"app"});
    CHECK(db.dependants("plugin").empty());
    CHECK((db.dependants("libc6") == std::vector<std::string>{"app", "plugin", "qtbase"}));
    CHECK((db.architectures() == std::vector<std::string>{"all", "armv7vehf-neon"}));
    Package p;
    p.name = "new";
    p.depends = {{"libc6"}, {"nosuch", "other"}, {"none", "qt"}, {"new"}, {"gone"}};
    CHECK((db.missing(p) == std::vector<std::string>{"nosuch", "gone"}));
    auto apps = db.applications();
    EQUAL(apps.size(), 3u);
    EQUAL(apps[0].package, "app");
    EQUAL(apps[0].title, "Aplikacja ż");
    EQUAL(apps[0].icon, "ios-app");
    EQUAL(apps[0].size, 1234u);
    for (auto &app : apps)
        EQUAL(app.removable, !db.find(app.package)->essential && db.dependants(app.package).empty());
    CHECK(db.applications("app", 1).size() == 1 && db.applications("app", 1)[0].package == "base" && db.applications("zzz").empty());
    CHECK(!apps[0].removable && !apps[1].removable && apps[2].removable);
    EQUAL(apps[1].package, "base");
    EQUAL(apps[1].title, "base");
    CHECK(db.hasApplication("app") && !db.hasApplication("libc6") && !db.hasApplication("gone") && !db.hasApplication("../x"));
    CHECK(!db.hasFeeds());
    put(t.path + "/var/lib/opkg/lists/feed", "");
    CHECK(db.hasFeeds());
    for (auto name : {"", "-x", "a b", "a/b", "a*", "a?", "a[b", "..", "ż"})
        CHECK(!validPackageName(name));
    for (auto name : {"a", "libstdc++6", "qt6-qpa_x.y", "0ad"})
        CHECK(validPackageName(name));
    CHECK(OpkgDb::parse("").empty() && OpkgDb::parse("x\n\n:\n\nPackage\n Package: a\n").empty());
}

static void testIpk()
{
    Temporary t;
    std::string path = t.path + "/a.ipk", control = "Package: app\nVersion: 1.0\nArchitecture: all\nDepends: x, y | z\n";
    for (auto compress : {"--zstd", "-z", "-J"}) {
        makeIpk(path, control, 5000, compress);
        Package p;
        CHECK(!readControl(path, p));
        CHECK(p.name == "app" && p.version == "1.0" && p.depends.size() == 2 && p.depends[1].size() == 2);
        uint64_t size;
        CHECK(!readSize(path, size, 1 << 20));
        CHECK(size > 12000 && size < 60000);
        EQUAL(readSize(path, size, 8000).code, "no_space");
        auto text = get(path);
        for (size_t n = 0; n < text.size(); n += 37) {
            put(t.path + "/cut", text.substr(0, n));
            Package q;
            readControl(t.path + "/cut", q);
            EQUAL(readSize(t.path + "/cut", size, 1 << 20).code, "bad_file");
        }
    }
    Package p;
    EQUAL(readControl(t.path + "/none", p).code, "bad_file");
    put(t.path + "/text", "not a package");
    EQUAL(readControl(t.path + "/text", p).code, "bad_file");
    makeIpk(path, "Package: a/../b\nVersion: 1\nArchitecture: all\n", 1);
    EQUAL(readControl(path, p).code, "bad_file");
    makeIpk(path, "Package: a\nArchitecture: all\n", 1);
    EQUAL(readControl(path, p).code, "bad_file");
    makeIpk(path, "Package: a\nVersion: 1\nArchitecture: all\n\nPackage: b\nVersion: 1\nArchitecture: all\n", 1);
    EQUAL(readControl(path, p).code, "bad_file");
}

static void testStore()
{
    Temporary t;
    std::string content(10000, 'c');
    auto bytes = reinterpret_cast<const uint8_t *>(content.data());
    uint32_t id, id2;
    {
        Store s(t.path, 50000000);
        CHECK(!s.present() && !s.expiry());
        CHECK(!s.begin(Store::Package, "n", 10000, digest(content), 100, id) && id && s.offset() == 0);
        CHECK(s.data(0, bytes, 4000, 200) && !s.data(5000, bytes, 10, 200) && !s.data(0, bytes, 10, 200) && !s.data(4000, bytes, 6001, 200));
        EQUAL(s.end(300).code, "incomplete");
        EQUAL(s.begin(Store::Package, "n", 5, digest("other"), 400, id2).code, "busy");
        CHECK(!s.begin(Store::Package, "n", 10000, digest(content), 500, id2) && id2 != id && s.offset() == 4000);
        EQUAL(s.expiry(), 600500u);
    }
    {
        // After a restart
        Store s(t.path, 50000000);
        CHECK(s.present() && s.offset() == 4000 && !s.complete() && s.expiry() == 50600000);
        CHECK(!s.begin(Store::Package, "n", 10000, digest(content), 500, id) && s.offset() == 4000);
        CHECK(s.data(4000, bytes, 6000, 600) && !s.end(700) && s.complete() && !s.end(800));
    }
    {
        Store s(t.path, 50000000);
        CHECK(s.complete());
        CHECK(!s.begin(Store::Package, "n", 10000, digest(content), 500, id) && s.offset() == 10000 && !s.end(501));
        CHECK(!s.moveTo(t.path + "/job.ipk") && !s.present());
        EQUAL(get(t.path + "/job.ipk"), content);
        CHECK(!s.moveBack(t.path + "/job.ipk", digest(content), 10000, 600) && s.complete());
    }
    {
        // Damaged on the disk
        put(t.path + "/data", std::string(10000, 'd'));
        Store s(t.path, 50000000);
        CHECK(!s.present() && access((t.path + "/data").c_str(), F_OK) < 0);
        // Wrong content
        CHECK(!s.begin(Store::Wallpaper, "n", 5, digest("right"), 1, id) && s.data(0, reinterpret_cast<const uint8_t *>("wrong"), 5, 2));
        EQUAL(s.end(3).code, "bad_checksum");
        CHECK(!s.present() && access((t.path + "/data").c_str(), F_OK) < 0 && access((t.path + "/meta").c_str(), F_OK) < 0);
        // Another file takes the place of one that nobody sends
        CHECK(!s.begin(Store::Wallpaper, "n", 5, digest("right"), 1, id) && s.data(0, reinterpret_cast<const uint8_t *>("rig"), 3, 2));
        CHECK(!s.begin(Store::Package, "n", 7, digest("another"), 20000, id) && s.offset() == 0 && s.kind() == Store::Package);
        EQUAL(s.begin(Store::Package, "n", UINT32_MAX, digest("big"), 20000, id).code, freeSpace(t.path) > UINT32_MAX + spaceReserve ? "" : "no_space");
    }
    {
        put(t.path + "/meta", "size=4\nsha256=" + std::string(64, '0') + "\nkind=package\ndone=0\n");
        put(t.path + "/data", "longer than it says");
        Store s(t.path, 50000000);
        CHECK(!s.present());
        put(t.path + "/meta", "size=99999999999\n");
        Store z(t.path, 50000000);
        CHECK(!z.present());
    }
}

static void testJobs()
{
    Temporary t;
    Job job{7, true, "app", "1:1.0"}, again;
    CHECK(!readJob(t.path, again) && writeJob(t.path, job) && readJob(t.path, again));
    CHECK(again.id == 7 && again.install && again.name == "app" && again.version == "1:1.0");
    Result r{job, Error("opkg", "x")}, back;
    r.error.numbers = {{"exit", 255}};
    r.error.texts = {{"log", "a\nb\\"}};
    r.error.names = {"one", "two"};
    CHECK(writeResult(t.path, r) && readResult(t.path, back));
    CHECK(back.error.code == "opkg" && back.error.numbers == r.error.numbers && back.error.texts == r.error.texts && back.error.names == r.error.names);
    clearJob(t.path);
    CHECK(!readJob(t.path, again) && readResult(t.path, back));
    put(t.path + "/job", "id=1\nop=install\nname=../../x\n");
    CHECK(!readJob(t.path, again));
}

int main()
{
    testSha();
    testText();
    testDb();
    testIpk();
    testStore();
    testJobs();
    puts("units: ok");
}

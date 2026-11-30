// SPDX-License-Identifier: GPL-3.0-or-later
#include "server.h"
#include "ipk.h"
#include "wm_stream.h"
#include <algorithm>
#include <cstring>
#include <dirent.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

static const int64_t minBattery = 15;
static const size_t maxWaiting = 4, listPage = 40;
static const int jobAttempts = 2;

static void putText(Writer &w, const std::string &text)
{
    wm_put_textn(&w, text.data(), text.size());
}

static void putError(Writer &w, const Error &error)
{
    wm_put_map(&w, 1 + !error.msg.empty() + error.numbers.size() + error.texts.size() + !error.names.empty());
    wm_put_text(&w, "code");
    putText(w, error.code);
    if (!error.msg.empty()) {
        wm_put_text(&w, "msg");
        putText(w, cleanText(error.msg, 1024));
    }
    for (auto &[key, value] : error.numbers) {
        putText(w, key);
        wm_put_int(&w, value);
    }
    for (auto &[key, value] : error.texts) {
        putText(w, key);
        putText(w, cleanText(value, 1024));
    }
    if (!error.names.empty()) {
        size_t count = std::min<size_t>(error.names.size(), 64);
        wm_put_text(&w, "names");
        wm_put_array(&w, count);
        for (size_t i = 0; i < count; i++)
            putText(w, cleanText(error.names[i], 128));
    }
}

static Error badRequest(const char *key)
{
    Error error("bad_request");
    if (key)
        error.texts = {{"key", key}};
    return error;
}

Client::Client(Kind k, Sink s) : kind(k), sink(std::move(s)), mtu(k == Phone ? WM_MTU_MIN : WM_STREAM_MTU), window(k == Phone ? 16384 : 65536), ackDistance(window / 4)
{
    wm_rx_init(&rx, rxBuffer, sizeof(rxBuffer));
}

Server::Server(Host &h, Config c)
    : host(h), config(std::move(c)), store(config.state, h.now()), phone(Client::Phone, [this](const uint8_t *chunk, size_t n) { host.notify(chunk, n); })
{
    attach(phone);
    if (readJob(config.state, job)) {
        jobRunning = true;
        runJob();
    } else {
        clearJob(config.state);
    }
}

// One phone at a time
bool Server::claim(const std::string &from, unsigned m)
{
    uint64_t now = host.now();
    if (from != device) {
        if (!device.empty() && (now - lastWrite < 30000 || (sender == &phone && store.running(now))))
            return false;
        endSession(phone);
        device = from;
    }
    lastWrite = now;
    phone.mtu = std::max<unsigned>(m, WM_MTU_MIN);
    return true;
}

// The session and its open requests
void Server::cancel(Client &c)
{
    c.session = false;
    waiting.erase(std::remove_if(waiting.begin(), waiting.end(), [&](auto &w) { return w.first == &c; }), waiting.end());
}

void Server::endSession(Client &c)
{
    cancel(c);
    if (sender == &c)
        gapSent = oldSent = 0;
    wm_rx_reset(&c.rx);
}

void Server::detach(Client &c)
{
    endSession(c);
    if (sender == &c)
        sender = nullptr;
    clients.erase(std::remove(clients.begin(), clients.end(), &c), clients.end());
}

void Server::disconnected(const std::string &from)
{
    if (!from.empty() && from != device)
        return;
    endSession(phone);
    device.clear();
}

void Server::subscription()
{
    endSession(phone);
}

void Server::send(Client &c, uint8_t type, uint16_t id, const Body &body)
{
    std::vector<uint8_t> message(WM_HEADER + WM_BODY_TO_PHONE);
    Writer w;
    wm_writer(&w, message.data() + WM_HEADER, WM_BODY_TO_PHONE);
    body(w);
    if (w.failed) {
        if (type != WM_ERROR)
            error(c, id, Error("internal", "the reply is too long"));
        return;
    }
    wm_header(message.data(), type, id, w.len);
    wm_tx tx;
    wm_tx_init(&tx, message.data(), WM_HEADER + w.len);
    uint8_t chunk[WM_CHUNK_MAX];
    while (size_t n = wm_tx_next(&tx, c.mtu, chunk))
        c.sink(chunk, n);
}

void Server::error(Client &c, uint16_t id, Error e)
{
    // On the way; before it the numbers are known
    if (e.code == "no_space" && e.numbers.empty())
        e.numbers = {{"need", spaceReserve}, {"free", std::max<int64_t>(0, freeSpace(config.state))}};
    send(c, WM_ERROR, id, [&](Writer &w) { putError(w, e); });
}

bool Server::request(const std::string &from, unsigned m, const uint8_t *value, size_t n)
{
    if (!claim(from, m))
        return false;
    request(phone, value, n);
    return true;
}

void Server::request(Client &c, const uint8_t *value, size_t n)
{
    wm_msg msg;
    if (wm_rx_feed(&c.rx, value, n, host.now(), &msg) == 1)
        handle(c, msg);
}

void Server::handle(Client &c, const wm_msg &msg)
{
    Request r{c, msg.type, msg.id, {}};
    if (!msg.id || !msg.type || msg.type > 0x3f)
        return;
    if (!wm_cbor_read(msg.body, msg.size, &r.body))
        return error(r, badRequest(nullptr));
    if (!c.session && r.type != WM_HELLO)
        return error(r, Error("hello"));
    dispatch(r);
}

void Server::dispatch(const Request &r)
{
    int64_t transfer;
    switch (r.type) {
    case WM_HELLO:
        return hello(r);
    case WM_BEGIN:
        return begin(r);
    case WM_LIST:
        return r.from.gone ? void() : list(r);
    case WM_INSTALL:
        return install(r);
    case WM_REMOVE:
        return remove(r);
    case WM_STATUS:
    case WM_END:
    case WM_ABORT:
        if (!wm_get_int(&r.body, "transfer", &transfer))
            return error(r, badRequest("transfer"));
        if (!store.present() || &r.from != sender || transfer != store.transfer()) {
            if (r.type == WM_ABORT)
                return reply(r, [](Writer &w) { wm_put_map(&w, 0); });
            return error(r, Error("not_found"));
        }
        if (r.type == WM_END)
            return end(r);
        if (saving)
            return error(r, Error("busy"));
        if (r.type == WM_ABORT) {
            store.remove();
            return reply(r, [](Writer &w) { wm_put_map(&w, 0); });
        }
        if (store.failure())
            return error(r, store.failure());
        acked = store.offset();
        return reply(r, [&](Writer &w) {
            wm_put_map(&w, 2);
            wm_put_text(&w, "transfer");
            wm_put_int(&w, transfer);
            wm_put_text(&w, "offset");
            wm_put_int(&w, store.offset());
        });
    case WM_RESULT_ACK: {
        int64_t id;
        if (!wm_get_int(&r.body, "job", &id))
            return error(r, badRequest("job"));
        Result result;
        // That of somebody else stays for them
        if (readResult(config.state, result) && result.job.id == id && result.job.computer == (r.from.kind == Client::Computer))
            unlink((config.state + "/result").c_str());
        return reply(r, [](Writer &w) { wm_put_map(&w, 0); });
    }
    default:
        return error(r, Error("unknown_type"));
    }
}

void Server::hello(const Request &r)
{
    int64_t v;
    if (!wm_get_int(&r.body, "v", &v))
        return error(r, badRequest("v"));
    if (v < 1) {
        Error e("version");
        e.numbers = {{"v", 1}};
        return error(r, e);
    }
    cancel(r.from);
    jobChanged(); // what it has to say comes in the reply
    r.from.session = true;
    Result result;
    bool kept = readResult(config.state, result) && result.job.computer == (r.from.kind == Client::Computer);
    if (kept)
        r.from.announced = result.job.id;
    auto architectures = OpkgDb(config.root).architectures();
    auto size = screen();
    reply(r, [&](Writer &w) {
        wm_put_map(&w, 6 + jobRunning + kept);
        wm_put_text(&w, "v");
        wm_put_int(&w, 1);
        wm_put_text(&w, "max_package");
        wm_put_int(&w, config.maxPackage);
        wm_put_text(&w, "max_wallpaper");
        wm_put_int(&w, config.maxWallpaper);
        wm_put_text(&w, "free");
        wm_put_int(&w, std::max<int64_t>(0, freeSpace(config.state)));
        wm_put_text(&w, "arch");
        wm_put_array(&w, architectures.size());
        for (auto &architecture : architectures)
            putText(w, cleanText(architecture, 64));
        wm_put_text(&w, "screen");
        wm_put_array(&w, 2);
        wm_put_int(&w, size[0]);
        wm_put_int(&w, size[1]);
        if (jobRunning) {
            wm_put_text(&w, "job");
            jobBody(w);
        }
        if (kept) {
            wm_put_text(&w, "result");
            writeResultBody(w, result);
        }
    });
}

std::vector<int> Server::screen() const
{
    std::string text;
    unsigned width = 0, height = 0;
    // "U:450x450p-30"
    if (readFile(config.root + "/sys/class/graphics/fb0/modes", text, 4096) &&
        sscanf(text.c_str(), "%*[^:]:%5ux%5u", &width, &height) == 2)
        return {int(width), int(height)};
    return {0, 0};
}

void Server::begin(const Request &r)
{
    const char *text;
    const uint8_t *bytes;
    size_t n;
    int64_t size;
    Store::Kind kind;
    Digest digest;
    if (!wm_get_text(&r.body, "kind", &text, &n))
        return error(r, badRequest("kind"));
    std::string wanted(text, n);
    if (wanted != "package" && wanted != "wallpaper")
        return error(r, badRequest("kind"));
    kind = wanted == "package" ? Store::Package : Store::Wallpaper;
    if (!wm_get_text(&r.body, "name", &text, &n) || n > 128)
        return error(r, badRequest("name"));
    std::string name(text, n);
    if (!wm_get_int(&r.body, "size", &size) || size < 1)
        return error(r, badRequest("size"));
    if (!wm_get_bytes(&r.body, "sha256", &bytes, &n) || n != digest.size())
        return error(r, badRequest("sha256"));
    std::copy(bytes, bytes + n, digest.begin());
    int64_t max = kind == Store::Package ? config.maxPackage : config.maxWallpaper;
    if (size > max) {
        Error e("too_large");
        e.numbers = {{"max", max}};
        return error(r, e);
    }
    if (saving)
        return error(r, Error("busy"));
    if (sender && sender != &r.from && store.recent(host.now()))
        return error(r, Error("busy", "another file is being sent"));
    uint32_t transfer;
    if (auto e = store.begin(kind, name, size, digest, host.now(), transfer))
        return error(r, e);
    sender = &r.from;
    acked = store.offset();
    gapSent = oldSent = 0;
    reply(r, [&](Writer &w) {
        wm_put_map(&w, 4);
        wm_put_text(&w, "transfer");
        wm_put_int(&w, transfer);
        wm_put_text(&w, "offset");
        wm_put_int(&w, store.offset());
        wm_put_text(&w, "window");
        wm_put_int(&w, r.from.window);
        wm_put_text(&w, "ack");
        wm_put_int(&w, r.from.ackDistance);
    });
}

void Server::ack(bool gap)
{
    acked = store.offset();
    send(*sender, WM_ACK, 0, [&](Writer &w) {
        wm_put_map(&w, 2 + gap);
        wm_put_text(&w, "transfer");
        wm_put_int(&w, store.transfer());
        wm_put_text(&w, "offset");
        wm_put_int(&w, store.offset());
        if (gap) {
            wm_put_text(&w, "gap");
            wm_put_bool(&w, true);
        }
    });
}

bool Server::data(const std::string &from, unsigned m, const uint8_t *value, size_t n)
{
    if (!claim(from, m))
        return false;
    data(phone, value, n);
    return true;
}

void Server::data(Client &c, const uint8_t *value, size_t n)
{
    wm_data d;
    if (!c.session || &c != sender || saving || !wm_data_read(value, n, &d) || !store.present() || d.transfer != store.transfer() || store.complete())
        return;
    uint64_t now = host.now();
    if (d.offset > store.total() || d.size > store.total() - d.offset)
        return;
    if (d.offset > store.offset()) {
        if (!gapSent && !store.failure()) {
            gapRepeats = 0;
            gapSent = now;
            ack(true);
        }
    } else if (d.offset < store.offset()) {
        if (!oldSent || now - oldSent >= 1000) {
            oldSent = now;
            ack(false);
        }
    } else if (store.data(d.offset, d.bytes, d.size, now)) {
        gapSent = 0;
        if (store.offset() - acked >= c.ackDistance || store.offset() == store.total())
            ack(false);
    }
}

void Server::end(const Request &r)
{
    if (saving) {
        if (waiting.size() >= maxWaiting)
            return error(r, Error("busy"));
        waiting.push_back({&r.from, r.id});
        return;
    }
    if (auto e = store.end(host.now()))
        return error(r, e);
    if (store.kind() == Store::Package)
        return reply(r, [](Writer &w) { wm_put_map(&w, 0); });
    if (store.saved())
        return wallpaperSaved(r.from, r.id);
    saveWallpaper(r);
}

static const char *pictureSuffix(const std::string &path)
{
    uint8_t head[8] = {0};
    if (FILE *f = fopen(path.c_str(), "re")) {
        if (fread(head, 1, sizeof(head), f) != sizeof(head))
            memset(head, 0, sizeof(head));
        fclose(f);
    }
    return !memcmp(head, "\xff\xd8\xff", 3) ? ".jpg" : !memcmp(head, "\x89PNG\r\n\x1a\n", 8) ? ".png" : nullptr;
}

std::string Server::wallpaperName() const
{
    const char *suffix = pictureSuffix(store.path());
    return suffix ? "phone-" + hex(store.digest().data(), 6) + suffix : "";
}

void Server::wallpaperSaved(Client &c, uint16_t id)
{
    send(c, WM_END + WM_REPLY, id, [&](Writer &w) {
        wm_put_map(&w, 1);
        wm_put_text(&w, "id");
        putText(w, "user/" + wallpaperName());
    });
}

// watch-wallpaper runs as the user: this process cannot write in a home
void Server::saveWallpaper(const Request &r)
{
    std::string name = wallpaperName();
    if (name.empty()) {
        store.remove();
        return error(r, Error("bad_file", "not a JPEG or PNG"));
    }
    if (!writeFile(config.runtime + "/wallpaper", "NAME=" + name + "\n"))
        return error(r, ioError("cannot start"));
    saving = true;
    waiting.push_back({&r.from, r.id});
    host.runUnit("watch-wallpaper.service", true, [this](int status) {
        saving = false;
        unlink((config.runtime + "/wallpaper").c_str());
        if (status == 0)
            store.setSaved();
        auto waiters = std::move(waiting);
        waiting.clear();
        for (auto &[c, id] : waiters) {
            if (status == 0)
                wallpaperSaved(*c, id);
            else
                error(*c, id, Error(status == wallpaperNoSpace ? "no_space" : "io", "cannot save the wallpaper"));
        }
    });
}

void Server::list(const Request &r)
{
    const char *text;
    size_t n;
    std::string after;
    wm_value v;
    if (wm_get_text(&r.body, "after", &text, &n))
        after.assign(text, n);
    else if (wm_get(&r.body, "after", &v))
        return error(r, badRequest("after"));
    OpkgDb db(config.root);
    if (!db.load())
        return error(r, ioError("cannot read the packages"));
    auto apps = db.applications(after, listPage + 1);
    size_t count = std::min<size_t>(apps.size(), listPage);
    reply(r, [&](Writer &w) {
        wm_put_map(&w, 2);
        wm_put_text(&w, "packages");
        wm_put_array(&w, count);
        for (auto app = apps.begin(); app != apps.begin() + count; ++app) {
            wm_put_map(&w, 5 + !app->icon.empty());
            wm_put_text(&w, "name");
            putText(w, app->package);
            wm_put_text(&w, "version");
            putText(w, app->version);
            wm_put_text(&w, "title");
            putText(w, app->title);
            if (!app->icon.empty()) {
                wm_put_text(&w, "icon");
                putText(w, app->icon);
            }
            wm_put_text(&w, "size");
            wm_put_int(&w, std::min<uint64_t>(app->size, INT64_MAX));
            wm_put_text(&w, "removable");
            wm_put_bool(&w, app->removable);
        }
        wm_put_text(&w, "more");
        wm_put_bool(&w, apps.size() > count);
    });
}

// Unknown is good enough
Error Server::battery() const
{
    std::string dir = config.root + "/sys/class/power_supply", text;
    int64_t level = -1;
    bool power = false;
    if (DIR *d = opendir(dir.c_str())) {
        while (auto entry = readdir(d)) {
            std::string supply = dir + "/" + entry->d_name;
            uint64_t capacity;
            if (entry->d_name[0] == '.' || !readFile(supply + "/type", text, 64) || trim(text) != "Battery")
                continue;
            if (readFile(supply + "/capacity", text, 64) && parseNumber(trim(text), capacity, 100))
                level = capacity;
            // "online" of a charger stays 1 off it on some watches
            if (readFile(supply + "/status", text, 64))
                power = power || trim(text) == "Charging" || trim(text) == "Full";
        }
        closedir(d);
    }
    if (level < 0 || level >= minBattery || power)
        return {};
    Error e("low_battery");
    e.numbers = {{"level", level}, {"min", minBattery}};
    return e;
}

void Server::install(const Request &r)
{
    const uint8_t *bytes;
    size_t n;
    if (!wm_get_bytes(&r.body, "sha256", &bytes, &n) || n != 32)
        return error(r, badRequest("sha256"));
    if (jobRunning)
        return busyWithJob(r);
    if (!store.complete() || store.kind() != Store::Package || memcmp(bytes, store.digest().data(), n))
        return error(r, Error("not_found"));
    Package package;
    if (auto e = readControl(store.path(), package))
        return error(r, e);
    OpkgDb db(config.root);
    auto architectures = db.architectures();
    if (std::find(architectures.begin(), architectures.end(), package.architecture) == architectures.end()) {
        Error e("wrong_arch");
        e.texts = {{"arch", cleanText(package.architecture, 64)}};
        return error(r, e);
    }
    // The job measures what is inside
    int64_t free = freeSpace(config.state);
    if (free >= 0 && free < store.total() + spaceReserve) {
        Error e("no_space");
        e.numbers = {{"need", store.total() + spaceReserve}, {"free", free}};
        return error(r, e);
    }
    if (auto e = battery())
        return error(r, e);
    if (db.load() && !db.hasFeeds()) {
        auto missing = db.missing(package);
        if (!missing.empty()) {
            Error e("missing_dependency");
            e.names = missing;
            return error(r, e);
        }
    }
    Job next;
    next.install = true;
    next.name = package.name;
    next.version = cleanText(package.version, 128);
    startJob(next, r);
}

void Server::remove(const Request &r)
{
    const char *text;
    size_t n;
    if (!wm_get_text(&r.body, "name", &text, &n))
        return error(r, badRequest("name"));
    std::string name(text, n);
    if (jobRunning)
        return busyWithJob(r);
    OpkgDb db(config.root);
    if (!db.load())
        return error(r, ioError("cannot read the packages"));
    auto package = db.find(name);
    if (!package || !db.hasApplication(name))
        return error(r, Error("not_found"));
    if (package->essential)
        return error(r, Error("not_removable"));
    auto dependants = db.dependants(name);
    if (!dependants.empty()) {
        Error e("has_dependants");
        e.names = dependants;
        return error(r, e);
    }
    if (auto e = battery())
        return error(r, e);
    Job next;
    next.name = name;
    startJob(next, r);
}

void Server::startJob(const Job &wanted, const Request &r)
{
    job = wanted;
    job.computer = r.from.kind == Client::Computer;
    while (!job.id) {
        if (getrandom(&job.id, sizeof(job.id), 0) != sizeof(job.id))
            return error(r, Error("internal", "no random numbers"));
        job.id &= INT32_MAX;
    }
    Digest digest = store.digest();
    uint32_t size = store.total();
    clearJob(config.state);
    if (job.install)
        if (auto e = store.moveTo(config.state + "/job.ipk"))
            return error(r, e);
    if (!writeJob(config.state, job)) {
        Error e = ioError("cannot start the job");
        unlink((config.state + "/job").c_str());
        if (job.install)
            store.moveBack(config.state + "/job.ipk", digest, size, host.now());
        return error(r, e);
    }
    unlink((config.state + "/result").c_str());
    jobRunning = true;
    jobStarts = 0;
    stage.clear();
    reply(r, [&](Writer &w) {
        wm_put_map(&w, 1);
        wm_put_text(&w, "job");
        wm_put_int(&w, job.id);
    });
    runJob();
}

// Also after a restart: a unit that still runs is only waited for, and one that was
// interrupted is started again to find out what came of it
void Server::runJob()
{
    if (jobStarts++ >= jobAttempts) {
        Result result{job, Error("interrupted")};
        if (writeResult(config.state, result))
            clearJob(config.state);
        else
            jobRunning = false;
        jobChanged();
        return;
    }
    host.runUnit("watch-package-job.service", false, [this](int) {
        jobChanged();
        if (jobRunning)
            runJob();
    });
}

void Server::writeResultBody(Writer &w, const Result &result)
{
    bool failed = bool(result.error);
    wm_put_map(&w, 4 + !result.job.version.empty() + failed);
    wm_put_text(&w, "job");
    wm_put_int(&w, result.job.id);
    wm_put_text(&w, "op");
    wm_put_text(&w, result.job.install ? "install" : "remove");
    wm_put_text(&w, "name");
    putText(w, result.job.name);
    if (!result.job.version.empty()) {
        wm_put_text(&w, "version");
        putText(w, result.job.version);
    }
    wm_put_text(&w, "ok");
    wm_put_bool(&w, !failed);
    if (failed) {
        wm_put_text(&w, "error");
        putError(w, result.error);
    }
}

void Server::jobBody(Writer &w)
{
    wm_put_map(&w, 4);
    wm_put_text(&w, "job");
    wm_put_int(&w, job.id);
    wm_put_text(&w, "op");
    wm_put_text(&w, job.install ? "install" : "remove");
    wm_put_text(&w, "name");
    putText(w, job.name);
    wm_put_text(&w, "stage");
    putText(w, stage.empty() ? "check" : stage);
}

void Server::busyWithJob(const Request &r)
{
    send(r.from, WM_ERROR, r.id, [&](Writer &w) {
        wm_put_map(&w, 2);
        wm_put_text(&w, "code");
        wm_put_text(&w, "busy");
        wm_put_text(&w, "job");
        jobBody(w);
    });
}

void Server::progress(const std::string &now)
{
    stage = now;
    for (auto c : clients)
        if (c->session)
            send(*c, WM_PROGRESS, 0, [&](Writer &w) { jobBody(w); });
}

void Server::jobChanged()
{
    if (!jobRunning)
        return;
    Job there;
    if (readJob(config.state, there) && there.id == job.id) {
        Record r;
        if (readRecord(config.state + "/progress", r) && !r["stage"].empty() && r["stage"] != stage)
            progress(cleanText(r["stage"], 32));
        return;
    }
    Result result;
    jobRunning = false;
    if (!readResult(config.state, result) || result.job.id != job.id)
        return;
    for (auto c : clients) {
        if (!c->session || c->announced == result.job.id)
            continue;
        c->announced = result.job.id;
        send(*c, WM_RESULT, 0, [&](Writer &w) { writeResultBody(w, result); });
    }
}

uint64_t Server::deadline()
{
    uint64_t next = saving ? 0 : store.expiry();
    if (gapSent && sender && sender->session && gapRepeats < 5 && (!next || gapSent + 1000 < next))
        next = gapSent + 1000;
    return next;
}

void Server::tick()
{
    uint64_t now = host.now();
    if (gapSent && sender && sender->session && gapRepeats < 5 && now >= gapSent + 1000 && store.present() && !store.complete()) {
        gapSent = now;
        gapRepeats++;
        ack(true);
    } else if (gapSent && now >= gapSent + 1000 && (!store.present() || store.complete())) {
        gapSent = 0;
    }
    if (!saving && store.expiry() && now >= store.expiry())
        store.remove();
}

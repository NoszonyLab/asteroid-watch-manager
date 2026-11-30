// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "jobs.h"
#include "opkgdb.h"
#include "store.h"
#include "wm_cbor.h"
#include "wm_frame.h"
#include <functional>

// The C name is also that of a function
using Writer = struct wm_writer;

// What the server needs from the system
class Host {
public:
    virtual ~Host() = default;
    virtual uint64_t now() = 0; // monotonic, milliseconds, not 0
    virtual void notify(const uint8_t *chunk, size_t size) = 0;
    // Starts a unit, or waits for it when it runs; again: starts it in any case.
    // status: its exit status, -1 when it could not be started
    virtual void runUnit(const char *unit, bool again, std::function<void(int status)> done) = 0;
};

struct Config {
    std::string root;                           // empty but in tests
    std::string state = "/var/lib/watch-packaged";
    std::string runtime = "/run/watch-packaged";
    uint32_t maxPackage = 64 << 20, maxWallpaper = 8 << 20;
};

// Exit status of watch-wallpaper
const int wallpaperNoSpace = 4;

// Somebody on the other end: the phone, or a computer on a stream
class Client {
public:
    enum Kind { Phone, Computer };
    using Sink = std::function<void(const uint8_t *chunk, size_t size)>;
    // The sink only takes the chunk: it does not call the server
    Client(Kind kind, Sink sink);
    Client(const Client &) = delete;
    bool gone = false; // nobody hears the answers

private:
    friend class Server;
    const Kind kind;
    Sink sink;
    unsigned mtu;
    const uint32_t window, ackDistance;
    uint8_t rxBuffer[WM_HEADER + WM_BODY_TO_WATCH];
    wm_rx rx;
    bool session = false;
    uint32_t announced = 0; // the job whose result is known there
};

// The protocol, without the bus
class Server {
public:
    Server(Host &host, Config config);

    // Clients on streams; one is there until it is detached
    void attach(Client &c) { clients.push_back(&c); }
    void detach(Client &c);
    void request(Client &c, const uint8_t *value, size_t n);
    void data(Client &c, const uint8_t *value, size_t n);

    // Values written by the phone. False: refused, it comes from another phone
    bool request(const std::string &device, unsigned mtu, const uint8_t *value, size_t n);
    bool data(const std::string &device, unsigned mtu, const uint8_t *value, size_t n);
    // Without a device: whichever it is
    void disconnected(const std::string &device = {});
    void subscription();

    // The job changed its files
    void jobChanged();
    // The next time at which tick() has something to do, 0: never
    uint64_t deadline();
    void tick();

private:
    using Body = std::function<void(Writer &)>;
    struct Request {
        Client &from;
        uint8_t type;
        uint16_t id;
        wm_value body;
    };

    bool claim(const std::string &device, unsigned mtu);
    void handle(Client &c, const wm_msg &msg);
    void dispatch(const Request &r);
    void send(Client &c, uint8_t type, uint16_t id, const Body &body);
    void reply(const Request &r, const Body &body) { send(r.from, r.type + WM_REPLY, r.id, body); }
    void error(Client &c, uint16_t id, Error error);
    void error(const Request &r, Error e) { error(r.from, r.id, std::move(e)); }
    void ack(bool gap);
    void cancel(Client &c);
    void endSession(Client &c);
    void hello(const Request &r);
    void begin(const Request &r);
    void end(const Request &r);
    void list(const Request &r);
    void install(const Request &r);
    void remove(const Request &r);
    void saveWallpaper(const Request &r);
    void wallpaperSaved(Client &c, uint16_t id);
    std::string wallpaperName() const;

    Error battery() const;
    std::vector<int> screen() const;
    void startJob(const Job &job, const Request &r);
    void runJob();
    void writeResultBody(Writer &w, const Result &result);
    void jobBody(Writer &w);
    void busyWithJob(const Request &r);
    void progress(const std::string &stage);

    Host &host;
    Config config;
    Store store;

    Client phone;
    std::string device; // of the phone
    uint64_t lastWrite = 0;
    std::vector<Client *> clients; // the phone as well
    std::vector<std::pair<Client *, uint16_t>> waiting; // END of a wallpaper

    Client *sender = nullptr; // whose transfer it is
    uint32_t acked = 0;
    uint64_t gapSent = 0, oldSent = 0;
    int gapRepeats = 0;
    bool saving = false;

    bool jobRunning = false;
    int jobStarts = 0;
    Job job;
    std::string stage;
};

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

// The protocol, without the bus
class Server {
public:
    Server(Host &host, Config config);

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
        uint8_t type;
        uint16_t id;
        wm_value body;
    };

    bool claim(const std::string &device, unsigned mtu);
    void handle(const wm_msg &msg);
    void dispatch(const Request &r);
    void send(uint8_t type, uint16_t id, const Body &body);
    void reply(const Request &r, const Body &body) { send(r.type + WM_REPLY, r.id, body); }
    void error(uint16_t id, Error error);
    void ack(bool gap);
    void endSession();
    void hello(const Request &r);
    void begin(const Request &r);
    void end(const Request &r);
    void list(const Request &r);
    void install(const Request &r);
    void remove(const Request &r);
    void saveWallpaper(uint16_t id);
    void wallpaperSaved(uint16_t id);
    std::string wallpaperName() const;

    Error battery() const;
    std::vector<int> screen() const;
    void startJob(const Job &job, uint16_t request, uint8_t type);
    void runJob();
    void writeResultBody(Writer &w, const Result &result);
    void jobBody(Writer &w);
    void busyWithJob(uint16_t id);
    void progress(const std::string &stage);

    Host &host;
    Config config;
    Store store;

    uint8_t rxBuffer[WM_HEADER + WM_BODY_TO_WATCH];
    wm_rx rx;
    std::string phone;
    uint64_t lastWrite = 0;
    unsigned mtu = WM_MTU_MIN;
    bool session = false;
    std::vector<uint16_t> waiting; // END of a wallpaper

    uint32_t acked = 0;
    uint64_t gapSent = 0, oldSent = 0;
    int gapRepeats = 0;
    bool saving = false;

    bool jobRunning = false;
    int jobStarts = 0;
    Job job;
    std::string stage;
    uint32_t announced = 0;
};

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "server.h"
#include <list>
#include <memory>
#include <systemd/sd-event.h>

// Clients on a Unix socket, with packets as in docs/protocol.md
class Streams {
public:
    // changed: after anything that reached the server
    Streams(sd_event *event, Server &server, std::function<void()> changed);
    ~Streams();
    // Listens on fd for root and for this user
    int listen(int fd, const char *user);

private:
    struct Stream;
    static int onConnection(sd_event_source *, int fd, uint32_t events, void *self);
    static int onStream(sd_event_source *, int fd, uint32_t events, void *stream);
    static int onMore(sd_event_source *, void *self);
    bool allowed(int fd) const;
    // False: it is over
    bool read(Stream &s);
    bool requests(Stream &s);
    // After it the stream may be gone
    void done(Stream &s, bool goesOn);
    bool write(Stream &s);
    void watch(Stream &s);
    void wake();
    void close(Stream &s);

    sd_event *event;
    Server &server;
    std::function<void()> changed;
    std::string user;
    sd_event_source *listener = nullptr;
    // Requests that were read; after everything else, and the phone
    sd_event_source *more = nullptr;
    std::list<std::unique_ptr<Stream>> streams;
};

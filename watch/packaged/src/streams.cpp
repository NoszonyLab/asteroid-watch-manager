// SPDX-License-Identifier: GPL-3.0-or-later
#include "streams.h"
#include "wm_stream.h"
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <pwd.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

static const size_t maxStreams = 4;
// Above the first no requests are read; events can come above the second only when nobody reads
static const size_t outFull = 65536, outMax = 1 << 20;
// How long requests of who has gone are still carried out
static const uint64_t deafUsec = 5000000;

struct Streams::Stream {
    Streams &all;
    Fd fd;
    Client client;
    wm_stream in;
    std::string pending, out; // not looked at, not sent
    sd_event_source *source = nullptr;
    bool ended = false; // not to be heard any more
    uint64_t deaf = 0; // since when it has gone, or reads no more: what it asked for is still done

    Stream(Streams &a, int f) : all(a), fd(f), client(Client::Computer, [this](const uint8_t *chunk, size_t n) { put(chunk, n); })
    {
        wm_stream_init(&in);
    }
    ~Stream()
    {
        sd_event_source_disable_unref(source);
    }

    bool waits() const { return ended || (!pending.empty() && out.size() < outFull); }

    void put(const uint8_t *chunk, size_t n)
    {
        if (ended || deaf)
            return;
        if (out.size() > outMax) {
            ended = true;
            return all.watch(*this);
        }
        uint8_t header[WM_STREAM_HEADER];
        wm_stream_header(header, WM_FILES, WM_RESPONSE, n);
        out.append(reinterpret_cast<char *>(header), sizeof(header));
        out.append(reinterpret_cast<const char *>(chunk), n);
        all.watch(*this);
    }
};

Streams::Streams(sd_event *e, Server &s, std::function<void()> c) : event(e), server(s), changed(std::move(c)) {}

Streams::~Streams()
{
    sd_event_source_disable_unref(listener);
    while (!streams.empty())
        close(*streams.front());
    sd_event_source_disable_unref(more);
}

int Streams::listen(int fd, const char *name)
{
    user = name;
    int r = sd_event_add_defer(event, &more, onMore, this);
    if (r < 0 || (r = sd_event_source_set_priority(more, SD_EVENT_PRIORITY_NORMAL + 1)) < 0 || (r = sd_event_source_set_enabled(more, SD_EVENT_OFF)) < 0)
        return r;
    return sd_event_add_io(event, &listener, fd, EPOLLIN, onConnection, this);
}

// The mode of the socket says the same
bool Streams::allowed(int fd) const
{
    ucred peer;
    socklen_t size = sizeof(peer);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) < 0)
        return false;
    if (peer.uid == 0)
        return true;
    passwd *pw = getpwnam(user.c_str());
    return pw && pw->pw_uid == peer.uid;
}

int Streams::onConnection(sd_event_source *, int listening, uint32_t, void *self)
{
    auto all = static_cast<Streams *>(self);
    int fd = accept4(listening, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (fd < 0)
        return 0;
    if (all->streams.size() >= maxStreams || !all->allowed(fd)) {
        ::close(fd);
        return 0;
    }
    all->streams.push_back(std::make_unique<Stream>(*all, fd));
    Stream &s = *all->streams.back();
    if (sd_event_add_io(all->event, &s.source, fd, EPOLLIN, onStream, &s) < 0) {
        all->streams.pop_back();
        return 0;
    }
    all->server.attach(s.client);
    return 0;
}

int Streams::onStream(sd_event_source *, int, uint32_t events, void *stream)
{
    auto &s = *static_cast<Stream *>(stream);
    Streams &all = s.all;
    if ((events & (EPOLLHUP | EPOLLERR)) || ((events & EPOLLOUT) && !all.write(s))) {
        if (!s.deaf)
            sd_event_now(all.event, CLOCK_BOOTTIME, &s.deaf);
        s.client.gone = true;
        s.out.clear();
    }
    // It is over when nothing is left to read, after the last request
    all.done(s, !s.pending.empty() || !(events & (EPOLLIN | EPOLLHUP | EPOLLERR)) || all.read(s));
    return 0;
}

// One request of one, who is the last one then
int Streams::onMore(sd_event_source *, void *self)
{
    Streams &all = *static_cast<Streams *>(self);
    auto next = std::find_if(all.streams.begin(), all.streams.end(), [](auto &s) { return s->waits(); });
    if (next == all.streams.end())
        return 0;
    all.streams.splice(all.streams.end(), all.streams, next);
    Stream &s = *all.streams.back();
    uint64_t now = 0;
    sd_event_now(all.event, CLOCK_BOOTTIME, &now);
    all.done(s, (!s.deaf || now - s.deaf < deafUsec) && all.requests(s));
    all.wake();
    return 0;
}

void Streams::done(Stream &s, bool goesOn)
{
    if (goesOn && !s.ended)
        watch(s);
    else
        close(s);
    changed();
}

bool Streams::read(Stream &s)
{
    char bytes[4096];
    ssize_t n = ::recv(s.fd, bytes, sizeof(bytes), 0);
    if (n < 0)
        return errno == EAGAIN || errno == EINTR;
    if (n == 0)
        return false;
    s.pending.append(bytes, n);
    return true;
}

// One, while there is room for its answer
bool Streams::requests(Stream &s)
{
    wm_packet p;
    size_t used;
    while (!s.pending.empty() && s.out.size() < outFull && !s.ended) {
        int r = wm_stream_feed(&s.in, reinterpret_cast<const uint8_t *>(s.pending.data()), s.pending.size(), &used, &p);
        if (r < 0)
            return false;
        s.pending.erase(0, used);
        if (r == 0)
            continue;
        if (p.service != WM_FILES || p.channel == WM_RESPONSE)
            return false;
        if (p.channel == WM_REQUEST) {
            server.request(s.client, p.value, p.size);
            break;
        }
        server.data(s.client, p.value, p.size);
    }
    return true;
}

bool Streams::write(Stream &s)
{
    ssize_t n = ::send(s.fd, s.out.data(), s.out.size(), MSG_NOSIGNAL);
    if (n < 0)
        return errno == EAGAIN || errno == EINTR;
    s.out.erase(0, n);
    return true;
}

void Streams::watch(Stream &s)
{
    uint32_t events = 0;
    if (s.pending.empty())
        events |= EPOLLIN;
    if (!s.out.empty())
        events |= EPOLLOUT;
    sd_event_source_set_io_events(s.source, events);
    // That it has gone would be said all the time
    sd_event_source_set_enabled(s.source, s.deaf && !s.pending.empty() ? SD_EVENT_OFF : SD_EVENT_ON);
    wake();
}

void Streams::wake()
{
    bool any = std::any_of(streams.begin(), streams.end(), [](auto &s) { return s->waits(); });
    sd_event_source_set_enabled(more, any ? SD_EVENT_ONESHOT : SD_EVENT_OFF);
}

void Streams::close(Stream &s)
{
    server.detach(s.client);
    streams.remove_if([&](auto &p) { return p.get() == &s; });
}

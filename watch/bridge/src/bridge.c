// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * watch-bridge: what SSH runs for a computer. Passes packets between its standard input and output and
 * the sockets of the settings and of watch-packaged, as in docs/protocol.md. It is the shell of its user as
 * well, so it does not look at its arguments, and of the packets only at the headers.
 */
#include "wm_stream.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#ifndef SETTINGS_SOCKET
#define SETTINGS_SOCKET "/run/watch-manager/settings"
#endif
#ifndef FILES_SOCKET
#define FILES_SOCKET "/run/watch-manager-files/socket"
#endif
#ifndef IDLE_MS
#define IDLE_MS 600000
#endif
/* For the last packets of a computer that has gone */
#define FLUSH_MS 5000

enum { PIECE = 4096 };

struct buffer {
    uint8_t bytes[4 * PIECE];
    size_t start, end;
};

struct service {
    int fd;
    struct wm_stream in;
    struct buffer out;
};

static struct service services[WM_FILES + 1];
static struct wm_stream from_computer;
static struct buffer pending, to_computer; /* not looked at yet; not written yet */
static uint64_t last;
static int timer;

static uint64_t now(void)
{
    struct timespec t;

    clock_gettime(CLOCK_BOOTTIME, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

/* The time of suspend counts, and the timer fires when it is over */
static void wake_at(uint64_t ms)
{
    struct itimerspec t = { .it_value = { .tv_sec = (time_t)(ms / 1000), .tv_nsec = (long)(ms % 1000) * 1000000 } };

    timerfd_settime(timer, TFD_TIMER_ABSTIME, &t, NULL);
}

static size_t length(const struct buffer *b)
{
    return b->end - b->start;
}

static size_t room(struct buffer *b)
{
    if (b->start) {
        memmove(b->bytes, b->bytes + b->start, length(b));
        b->end -= b->start;
        b->start = 0;
    }
    return sizeof(b->bytes) - b->end;
}

static void append(struct buffer *b, const void *bytes, size_t n)
{
    memcpy(b->bytes + b->end, bytes, n);
    b->end += n;
}

static bool again(void)
{
    return errno == EAGAIN || errno == EINTR;
}

static int ended(const char *why)
{
    fprintf(stderr, "watch-bridge: %s\n", why);
    return 1;
}

static int connect_to(const char *path)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);

    strncpy(a.sun_path, path, sizeof(a.sun_path) - 1);
    if (fd >= 0 && connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        fprintf(stderr, "watch-bridge: %s: %s\n", path, strerror(errno));
        close(fd);
        fd = -1;
    }
    return fd;
}

/* {"bridge": 1, "services": [...]} */
static void greet(void)
{
    uint8_t map[32] = "\xa2\x66" "bridge" "\x01\x68" "services" "\x80", header[WM_STREAM_HEADER];
    size_t list = 18, n = list + 1;

    for (int s = WM_SETTINGS; s <= WM_FILES; s++)
        if (services[s].fd >= 0) {
            map[list]++;
            map[n++] = (uint8_t)s;
        }
    wm_stream_header(header, WM_BRIDGE, WM_RESPONSE, n);
    append(&to_computer, header, sizeof(header));
    append(&to_computer, map, n);
}

/* Packets of the computer go to where they are for. NULL, or why that is the end. */
static const char *distribute(void)
{
    struct wm_packet p;
    size_t used;

    /* A packet that begins in what is pending is at most WM_STREAM_MAX long */
    while (length(&pending)) {
        for (int s = WM_SETTINGS; s <= WM_FILES; s++)
            if (services[s].fd >= 0 && room(&services[s].out) < WM_STREAM_MAX)
                return NULL;
        int r = wm_stream_feed(&from_computer, pending.bytes + pending.start, length(&pending), &used, &p);
        if (r < 0)
            return "not a packet";
        pending.start += used;
        if (r == 0)
            continue;
        if (p.service == WM_BRIDGE || p.channel == WM_RESPONSE)
            return "a packet that is not for the watch";
        if (services[p.service].fd < 0)
            return "a packet for a service that is not there";
        append(&services[p.service].out, p.whole, WM_STREAM_HEADER + p.size);
        last = now();
    }
    return NULL;
}

static const char *from_service(int service)
{
    struct service *s = &services[service];
    uint8_t bytes[PIECE];
    ssize_t n = recv(s->fd, bytes, sizeof(bytes), 0);
    struct wm_packet p;

    if (n < 0)
        return again() ? NULL : "a service broke";
    if (n == 0)
        return "a service ended";
    for (size_t at = 0, used; at < (size_t)n; at += used) {
        int r = wm_stream_feed(&s->in, bytes + at, (size_t)n - at, &used, &p);
        if (r < 0 || (r == 1 && (p.service != service || p.channel != WM_RESPONSE)))
            return "a service sent something else";
        if (r == 1) {
            append(&to_computer, p.whole, WM_STREAM_HEADER + p.size);
            last = now();
        }
    }
    return NULL;
}

/* False when it cannot be written any more */
static bool flush(int fd, struct buffer *b)
{
    ssize_t n = write(fd, b->bytes + b->start, length(b));

    if (n < 0)
        return again();
    b->start += (size_t)n;
    return true;
}

static int bridge(void)
{
    /* Nothing comes from the computer any more; nobody reads there; one of them, since "last" */
    bool silent = false, deaf = false, leaving = false;
    const char *over = NULL; /* why, when only what there is for the computer is left to do */

    for (;;) {
        struct pollfd p[5] = { { .fd = -1 }, { .fd = -1 }, { .fd = -1 }, { .fd = -1 }, { .fd = timer, .events = POLLIN } };
        bool left = length(&pending) > 0;
        const char *why, *was_over = over;
        uint64_t t = now(), end = last + (leaving || over ? FLUSH_MS : IDLE_MS);

        if (!silent && !over && room(&pending) >= PIECE)
            p[0] = (struct pollfd){ .fd = STDIN_FILENO, .events = POLLIN };
        /* POLLERR also when nothing waits: nobody reads any more */
        if (!deaf)
            p[1] = (struct pollfd){ .fd = STDOUT_FILENO, .events = length(&to_computer) ? POLLOUT : 0 };
        for (int s = WM_SETTINGS; s <= WM_FILES; s++) {
            short events = 0;
            if (services[s].fd < 0 || over)
                continue;
            if (length(&services[s].out)) {
                events |= POLLOUT;
                left = true;
            }
            /* The rest of a packet that is there already, and all that comes with it */
            if (!leaving && room(&to_computer) >= PIECE + WM_STREAM_MAX)
                events |= POLLIN;
            if (events)
                p[1 + s] = (struct pollfd){ .fd = services[s].fd, .events = events };
        }
        if (over && (deaf || !length(&to_computer)))
            return ended(over);
        if (silent && !left)
            return 0;
        if (t >= end)
            return over ? ended(over) : leaving ? 0 : ended("idle");
        wake_at(end);
        if (poll(p, 5, -1) < 0 && errno != EINTR)
            return ended(strerror(errno));

        if (p[0].revents) {
            ssize_t n = read(STDIN_FILENO, pending.bytes + pending.end, PIECE);
            if (n > 0)
                pending.end += (size_t)n;
            else if (n == 0 || !again())
                silent = true;
        }
        if ((p[1].revents & (POLLERR | POLLHUP | POLLNVAL)) || ((p[1].revents & POLLOUT) && !flush(STDOUT_FILENO, &to_computer)))
            deaf = true;
        if ((silent || deaf) && !leaving) {
            leaving = true;
            last = now();
        }
        for (int s = WM_SETTINGS; s <= WM_FILES; s++) {
            if ((p[1 + s].revents & POLLOUT) && !flush(services[s].fd, &services[s].out))
                over = "a service broke";
            /* The other one may have taken the room */
            if ((p[1 + s].revents & (POLLIN | POLLHUP | POLLERR)) && (p[1 + s].events & POLLIN)
                && room(&to_computer) >= PIECE + WM_STREAM_MAX && (why = from_service(s)))
                over = why;
        }
        if (!over && (why = distribute()))
            over = why;
        if (over && !was_over)
            last = now();
    }
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    fcntl(STDIN_FILENO, F_SETFL, fcntl(STDIN_FILENO, F_GETFL) | O_NONBLOCK);
    fcntl(STDOUT_FILENO, F_SETFL, fcntl(STDOUT_FILENO, F_GETFL) | O_NONBLOCK);
    timer = timerfd_create(CLOCK_BOOTTIME, TFD_CLOEXEC | TFD_NONBLOCK);
    if (timer < 0)
        return ended(strerror(errno));
    services[WM_BRIDGE].fd = -1;
    services[WM_SETTINGS].fd = connect_to(SETTINGS_SOCKET);
    services[WM_FILES].fd = connect_to(FILES_SOCKET);
    wm_stream_init(&from_computer);
    for (int s = WM_SETTINGS; s <= WM_FILES; s++)
        wm_stream_init(&services[s].in);
    last = now();
    greet();
    return bridge();
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../wm_cbor.h"
#include "../wm_frame.h"
#include "../wm_stream.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
#define CHECK(c, name) do { checks++; if (!(c)) { failures++; printf("%s:%d: %s: %s\n", __FILE__, __LINE__, name, #c); } } while (0)

/* In its own allocation of exactly that size, so that the sanitizer sees a read behind it */
static uint8_t *hex(const char *s, size_t *n)
{
    *n = strlen(s) / 2;
    uint8_t *d = malloc(*n ? *n : 1);
    for (size_t i = 0; i < *n; i++) {
        unsigned b;
        sscanf(s + 2 * i, "%2x", &b);
        d[i] = (uint8_t)b;
    }
    return d;
}

static void put_hex(struct wm_writer *w, const char *s)
{
    size_t n;
    uint8_t *d = hex(s, &n);
    wm_put_bytes(w, d, n);
    free(d);
}

#include "cases.h"

static void copy(const struct wm_value *v, struct wm_writer *w)
{
    struct wm_value k, e;
    struct wm_iter it = wm_iter(v);

    switch (v->type) {
    case WM_NULL: wm_put_null(w); break;
    case WM_BOOL: wm_put_bool(w, v->b); break;
    case WM_INT: wm_put_int(w, v->i); break;
    case WM_BYTES: wm_put_bytes(w, v->s, v->n); break;
    case WM_TEXT: wm_put_textn(w, (const char *)v->s, v->n); break;
    case WM_ARRAY: wm_put_array(w, v->count); break;
    case WM_MAP: wm_put_map(w, v->count); break;
    }
    while (wm_next(&it, &k, &e)) {
        if (it.map)
            copy(&k, w);
        copy(&e, w);
    }
}

static void test_messages(void)
{
    static uint8_t buf[70000], rxbuf[70000], out[70000];

    for (size_t i = 0; i < sizeof(messages) / sizeof(*messages); i++) {
        const char *name = messages[i].name;
        size_t size, n;
        uint8_t *want = hex(messages[i].message, &size), chunk[WM_CHUNK_MAX];
        struct wm_writer w;
        struct wm_tx tx;
        struct wm_rx rx;
        struct wm_msg m;
        struct wm_value map;
        int c = 0;

        wm_writer(&w, buf + WM_HEADER, sizeof(buf) - WM_HEADER);
        messages[i].body(&w);
        wm_header(buf, (uint8_t)messages[i].type, (uint16_t)messages[i].id, (uint16_t)w.len);
        CHECK(!w.failed && w.len + WM_HEADER == size && memcmp(buf, want, size) == 0, name);

        wm_rx_init(&rx, rxbuf, sizeof(rxbuf));
        wm_tx_init(&tx, buf, size);
        while ((n = wm_tx_next(&tx, messages[i].mtu, chunk))) {
            size_t wn;
            uint8_t *wc = hex(messages[i].chunks[c] ? messages[i].chunks[c] : "", &wn);
            CHECK(wn == n && memcmp(wc, chunk, n) == 0, name);
            c++;
            int got = wm_rx_feed(&rx, wc, wn, 0, &m);
            CHECK(got == (messages[i].chunks[c] == NULL), name);
            free(wc);
        }
        CHECK(messages[i].chunks[c] == NULL && m.type == messages[i].type && m.id == messages[i].id, name);
        CHECK(m.size == size - WM_HEADER && memcmp(m.body, want + WM_HEADER, m.size) == 0, name);
        if (wm_cbor_read(m.body, m.size, &map)) {
            wm_writer(&w, out, sizeof(out));
            copy(&map, &w);
            CHECK(!w.failed && w.len == m.size && memcmp(out, m.body, m.size) == 0, name);
            /* Every shorter buffer fails and is not written beyond its end */
            for (size_t cap = 0; cap < m.size && cap < 300; cap++) {
                uint8_t *small = malloc(cap ? cap : 1);
                wm_writer(&w, small, cap);
                copy(&map, &w);
                CHECK(w.failed && w.len <= cap, name);
                free(small);
            }
        } else {
            CHECK(false, name);
        }
        /* No cut body is accepted */
        for (size_t cut = 0; cut < m.size && cut < 600; cut++) {
            uint8_t *part = malloc(cut ? cut : 1);
            memcpy(part, m.body, cut);
            CHECK(!wm_cbor_read(part, cut, &map), name);
            free(part);
        }
        free(want);
    }
}

static void test_bodies(void)
{
    for (size_t i = 0; i < sizeof(bodies) / sizeof(*bodies); i++) {
        size_t n;
        uint8_t *d = hex(bodies[i].cbor, &n);
        struct wm_value map;
        CHECK(wm_cbor_read(d, n, &map) == bodies[i].ok, bodies[i].name);
        free(d);
    }
}

static void test_streams(void)
{
    for (size_t i = 0; i < sizeof(streams) / sizeof(*streams); i++) {
        const char *name = streams[i].name;
        size_t cap = WM_HEADER + streams[i].limit;
        uint8_t *buf = malloc(cap);
        struct wm_rx rx;
        struct wm_msg m;
        int got = 0;

        wm_rx_init(&rx, buf, cap);
        for (int c = 0; c < streams[i].nchunks; c++) {
            size_t n;
            uint8_t *d = hex(streams[i].chunks[c], &n);
            if (wm_rx_feed(&rx, d, n, 0, &m) == 1 && m.id != 0) {
                size_t bn = 0;
                uint8_t *b = got < streams[i].nmessages ? hex(streams[i].messages[got].body, &bn) : NULL;
                CHECK(b && m.type == streams[i].messages[got].type && m.id == streams[i].messages[got].id, name);
                CHECK(b && m.size == bn && (bn == 0 || memcmp(m.body, b, bn) == 0), name);
                free(b);
                got++;
            }
            free(d);
        }
        CHECK(got == streams[i].nmessages, name);
        free(buf);
    }
}

/* In pieces of every length */
static void test_packets(void)
{
    for (size_t i = 0; i < sizeof(packets) / sizeof(*packets); i++) {
        const char *name = packets[i].name;
        size_t n;
        uint8_t *d = hex(packets[i].bytes, &n);

        for (size_t piece = 1; piece <= n; piece = piece < 8 ? piece + 1 : piece * 2 + 1) {
            struct wm_stream s;
            struct wm_packet p;
            int got = 0, r = 0;

            wm_stream_init(&s);
            for (size_t at = 0; at < n && r >= 0;) {
                size_t used, part = n - at < piece ? n - at : piece;
                uint8_t *own = malloc(part);
                memcpy(own, d + at, part);
                r = wm_stream_feed(&s, own, part, &used, &p);
                free(own);
                CHECK(r < 0 || (used > 0 && used <= part), name);
                at += used;
                if (r != 1)
                    continue;
                size_t vn = 0;
                uint8_t *v = got < packets[i].npackets ? hex(packets[i].packets[got].value, &vn) : NULL;
                CHECK(v && p.service == packets[i].packets[got].service && p.channel == packets[i].packets[got].channel
                      && p.size == vn && memcmp(p.value, v, vn) == 0, name);
                uint8_t header[WM_STREAM_HEADER];
                wm_stream_header(header, p.service, p.channel, p.size);
                CHECK(p.value == p.whole + WM_STREAM_HEADER && memcmp(header, p.whole, sizeof(header)) == 0, name);
                free(v);
                got++;
            }
            CHECK(got == packets[i].npackets && (r < 0) == packets[i].refused, name);
            /* Refused for good */
            size_t used;
            CHECK(r >= 0 || wm_stream_feed(&s, (const uint8_t *)"\1\1\1\0a", 5, &used, &p) == -1, name);
        }
        free(d);
    }
}

static void test_rest(void)
{
    static const uint8_t body[] = { 0xa1, 0x61, 'v', 0x01 };
    uint8_t buf[64], data[WM_HEADER + sizeof(body)], chunk[WM_CHUNK_MAX];
    struct wm_rx rx;
    struct wm_tx tx;
    struct wm_msg m;
    struct wm_value map;
    const char *s;
    size_t n;
    int64_t v = 5;
    bool b;

    CHECK(wm_cbor_read(body, sizeof(body), &map) && wm_get_int(&map, "v", &v) && v == 1, "get");
    CHECK(!wm_get_int(&map, "w", &v) && !wm_get_bool(&map, "v", &b) && !wm_get_text(&map, "v", &s, &n) && v == 1, "get of another type");

    wm_header(data, WM_HELLO, 1, sizeof(body));
    memcpy(data + WM_HEADER, body, sizeof(body));
    wm_rx_init(&rx, buf, sizeof(buf));
    uint8_t first[] = { 0x80, data[0], data[1], data[2], data[3], data[4], data[5] };
    uint8_t rest[] = { 0x01, data[6], data[7], data[8] };
    CHECK(wm_rx_feed(&rx, first, sizeof(first), 0, &m) == 0 && wm_rx_feed(&rx, rest, sizeof(rest), WM_RX_TIMEOUT_MS, &m) == 1, "in time");
    CHECK(wm_rx_feed(&rx, first, sizeof(first), 0, &m) == 0 && wm_rx_feed(&rx, rest, sizeof(rest), WM_RX_TIMEOUT_MS + 1, &m) == -1, "too late");
    CHECK(wm_rx_feed(&rx, first, sizeof(first), 0, &m) == 0, "reset");
    wm_rx_reset(&rx);
    CHECK(wm_rx_feed(&rx, rest, sizeof(rest), 0, &m) == -1, "reset");
    wm_tx_init(&tx, data, sizeof(data));
    CHECK(wm_tx_next(&tx, 0, chunk) == sizeof(data) + 1 && wm_tx_next(&tx, 0, chunk) == 0, "MTU 0");

    for (size_t i = 0; i < sizeof(datas) / sizeof(*datas); i++) {
        size_t vn, bn;
        uint8_t *value = hex(datas[i].value, &vn), *bytes = hex(datas[i].bytes, &bn);
        struct wm_data d;
        CHECK(wm_data_read(value, vn, &d) && d.transfer == datas[i].transfer && d.offset == datas[i].offset
              && d.size == bn && memcmp(d.bytes, bytes, bn) == 0, "data");
        CHECK(!wm_data_read(value, WM_DATA_HEADER, &d) && !wm_data_read(value, 0, &d), "short data");
        free(value);
        free(bytes);
    }
    CHECK(wm_utf8((const uint8_t *)"\xf4\x8f\xbf\xbf", 4) && !wm_utf8((const uint8_t *)"\xf4\x90\x80\x80", 4), "utf8");

    struct wm_writer w;
    wm_writer(&w, buf, sizeof(buf));
    wm_put_textn(&w, "a\0b", 3);
    CHECK(w.failed, "NUL");
}

int main(void)
{
    test_messages();
    test_bodies();
    test_streams();
    test_packets();
    test_rest();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}

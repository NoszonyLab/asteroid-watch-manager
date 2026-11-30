/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A stream of values: length (u16), time step (u8), bytes. What comes out whole is read, written again and compared. */
#include "../wm_cbor.h"
#include "../wm_frame.h"
#include "../wm_stream.h"

#include <stdlib.h>
#include <string.h>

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
    size_t n = 0;
    while (wm_next(&it, &k, &e)) {
        struct wm_value found;
        n++;
        if (it.map) {
            char key[32];
            copy(&k, w);
            if (k.n < sizeof(key)) {
                memcpy(key, k.s, k.n);
                key[k.n] = 0;
                if (!wm_get(v, key, &found) || found.type != e.type)
                    abort();
            }
        }
        copy(&e, w);
    }
    if ((v->type == WM_ARRAY || v->type == WM_MAP) && n != v->count)
        abort();
}

static void body(const uint8_t *data, size_t size)
{
    struct wm_value map;
    if (!wm_cbor_read(data, size, &map))
        return;
    uint8_t *a = malloc(size), *b = malloc(size);
    struct wm_writer w, w2;
    wm_writer(&w, a, size);
    copy(&map, &w);
    /* The shortest form is never longer, is read again and stays the same */
    if (w.failed || !wm_cbor_read(a, w.len, &map))
        abort();
    wm_writer(&w2, b, size);
    copy(&map, &w2);
    if (w2.failed || w2.len != w.len || memcmp(a, b, w.len))
        abort();
    free(a);
    free(b);
}

static void stream(const uint8_t *data, size_t size)
{
    struct wm_stream s;
    struct wm_packet p;
    size_t used, piece = size ? data[0] % 64 + 1u : 1;
    int r = 0;

    wm_stream_init(&s);
    for (size_t at = 0; at < size && r >= 0; at += used) {
        size_t n = size - at < piece ? size - at : piece;
        r = wm_stream_feed(&s, data + at, n, &used, &p);
        if (r >= 0 && (used == 0 || used > n))
            abort();
        if (r == 1 && (p.size < 1 || p.size > WM_CHUNK_MAX || p.service > WM_FILES || memcmp(p.value, p.whole + WM_STREAM_HEADER, p.size)))
            abort();
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    enum { CAP = WM_HEADER + WM_BODY_TO_WATCH };
    uint8_t *buf = malloc(CAP);
    struct wm_rx rx;
    uint64_t now = 0;

    body(data, size);
    stream(data, size);
    wm_rx_init(&rx, buf, CAP);
    while (size >= 3) {
        size_t n = data[0] | (data[1] & 3) << 8;
        now += data[2] * 100u;
        data += 3;
        size -= 3;
        if (n > size)
            n = size;
        uint8_t *value = malloc(n ? n : 1);
        memcpy(value, data, n);
        struct wm_msg m;
        struct wm_data d;
        if (wm_rx_feed(&rx, value, n, now, &m) == 1) {
            uint8_t *copied = malloc(m.size ? m.size : 1);
            memcpy(copied, m.body, m.size);
            body(copied, m.size);
            /* Cut again it comes out the same */
            uint8_t *whole = malloc(WM_HEADER + m.size), *buf2 = malloc(CAP), chunk[WM_CHUNK_MAX];
            size_t len, all = WM_HEADER + m.size;
            struct wm_rx rx2;
            struct wm_tx tx;
            struct wm_msg m2;
            int got = 0;
            wm_header(whole, m.type, m.id, (uint16_t)m.size);
            memcpy(whole + WM_HEADER, copied, m.size);
            wm_rx_init(&rx2, buf2, CAP);
            wm_tx_init(&tx, whole, all);
            while ((len = wm_tx_next(&tx, 20u + (unsigned)(now % 600), chunk)))
                got = wm_rx_feed(&rx2, chunk, len, now, &m2);
            if (got != 1 || m2.size != m.size || m2.type != m.type || m2.id != m.id || memcmp(m2.body, copied, m.size))
                abort();
            free(whole);
            free(buf2);
            free(copied);
        }
        if (wm_data_read(value, n, &d) && d.size) {
            volatile uint8_t last = d.bytes[d.size - 1];
            (void)last;
        }
        free(value);
        data += n;
        size -= n;
    }
    free(buf);
    return 0;
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "wm_stream.h"

#include <string.h>

void wm_stream_init(struct wm_stream *s)
{
    s->len = 0;
}

static size_t size_of(const uint8_t *header)
{
    return (size_t)(header[2] | header[3] << 8);
}

static int valid(const uint8_t *header)
{
    return header[0] <= WM_FILES && header[1] >= WM_REQUEST && header[1] <= WM_DATA_VALUE &&
           (header[1] != WM_DATA_VALUE || header[0] == WM_FILES) && size_of(header) >= 1 && size_of(header) <= WM_CHUNK_MAX;
}

/* Copies until buf has end bytes */
static int fill(struct wm_stream *s, size_t end, const uint8_t **bytes, size_t *n)
{
    size_t take = end - s->len < *n ? end - s->len : *n;

    memcpy(s->buf + s->len, *bytes, take);
    s->len += take;
    *bytes += take;
    *n -= take;
    return s->len == end;
}

int wm_stream_feed(struct wm_stream *s, const uint8_t *bytes, size_t n, size_t *used, struct wm_packet *packet)
{
    size_t all = n;

    *used = 0;
    if (s->len == (size_t)-1)
        return -1;
    if (s->len < WM_STREAM_HEADER && !fill(s, WM_STREAM_HEADER, &bytes, &n)) {
        *used = all - n;
        return 0;
    }
    if (!valid(s->buf)) {
        s->len = (size_t)-1;
        return -1;
    }
    if (!fill(s, WM_STREAM_HEADER + size_of(s->buf), &bytes, &n)) {
        *used = all - n;
        return 0;
    }
    *used = all - n;
    packet->service = s->buf[0];
    packet->channel = s->buf[1];
    packet->value = s->buf + WM_STREAM_HEADER;
    packet->size = s->len - WM_STREAM_HEADER;
    packet->whole = s->buf;
    s->len = 0;
    return 1;
}

void wm_stream_header(uint8_t header[WM_STREAM_HEADER], uint8_t service, uint8_t channel, size_t size)
{
    header[0] = service;
    header[1] = channel;
    header[2] = (uint8_t)size;
    header[3] = (uint8_t)(size >> 8);
}

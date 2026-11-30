/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Values of the characteristics over a stream, as in docs/protocol.md */
#ifndef WM_STREAM_H
#define WM_STREAM_H

#include <stddef.h>
#include <stdint.h>

#include "wm_frame.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WM_STREAM_HEADER 4
#define WM_STREAM_MAX (WM_STREAM_HEADER + WM_CHUNK_MAX)
/* The MTU that gives the longest values */
#define WM_STREAM_MTU (WM_CHUNK_MAX + 3)

enum wm_service { WM_BRIDGE = 0, WM_SETTINGS = 1, WM_FILES = 2 };
enum wm_channel { WM_REQUEST = 1, WM_RESPONSE = 2, WM_DATA_VALUE = 3 };

struct wm_stream {
    uint8_t buf[WM_STREAM_MAX];
    size_t len;
};

struct wm_packet {
    uint8_t service, channel;
    const uint8_t *value; /* valid until the next call with the same stream */
    size_t size;
    const uint8_t *whole; /* with its header */
};

void wm_stream_init(struct wm_stream *s);
/* Takes bytes up to the end of a packet, *used of them. 1: *packet is complete, 0: more bytes are needed,
 * -1: not a packet, nothing can be read from this stream any more. */
int wm_stream_feed(struct wm_stream *s, const uint8_t *bytes, size_t n, size_t *used, struct wm_packet *packet);
/* size is 1 to WM_CHUNK_MAX */
void wm_stream_header(uint8_t header[WM_STREAM_HEADER], uint8_t service, uint8_t channel, size_t size);

#ifdef __cplusplus
}
#endif
#endif

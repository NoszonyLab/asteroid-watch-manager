/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Messages cut into the values of a characteristic, as in docs/protocol.md */
#ifndef WM_FRAME_H
#define WM_FRAME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WM_HEADER 5
#define WM_CHUNK_MAX 512
#define WM_MTU_MIN 23
#define WM_BODY_TO_WATCH 4096
#define WM_BODY_TO_PHONE 60000
#define WM_RX_TIMEOUT_MS 10000
#define WM_DATA_HEADER 8

#define WM_SETTINGS_SERVICE "00002071-0000-0000-0000-00A57E401D05"
#define WM_SETTINGS_REQUEST "00002001-0000-0000-0000-00A57E401D05"
#define WM_SETTINGS_RESPONSE "00002002-0000-0000-0000-00A57E401D05"
#define WM_FILES_SERVICE "00003071-0000-0000-0000-00A57E401D05"
#define WM_FILES_REQUEST "00003001-0000-0000-0000-00A57E401D05"
#define WM_FILES_RESPONSE "00003002-0000-0000-0000-00A57E401D05"
#define WM_FILES_DATA "00003003-0000-0000-0000-00A57E401D05"

enum wm_message {
    WM_HELLO = 0x01, WM_SCHEMA, WM_SET, WM_ITEMS, WM_PREVIEW,
    WM_BEGIN = 0x10, WM_STATUS, WM_END, WM_ABORT,
    WM_LIST = 0x20, WM_INSTALL, WM_REMOVE, WM_RESULT_ACK,
    WM_CHANGED = 0x40, WM_ACK, WM_PROGRESS, WM_RESULT,
    WM_REPLY = 0x80, /* added to the request */
    WM_ERROR = 0xff
};

struct wm_msg {
    uint8_t type;
    uint16_t id;
    const uint8_t *body; /* valid until the next call with the same receiver */
    size_t size;
};

/* buf holds a message, WM_HEADER + body limit */
struct wm_rx {
    uint8_t *buf;
    size_t cap, len;
    uint8_t next;
    bool open;
    uint64_t last;
};
void wm_rx_init(struct wm_rx *rx, uint8_t *buf, size_t cap);
void wm_rx_reset(struct wm_rx *rx);
/* 1: *msg is complete, 0: not yet, -1: the value was dropped, with the message it belongs to.
 * now is a monotonic clock in milliseconds. */
int wm_rx_feed(struct wm_rx *rx, const uint8_t *value, size_t n, uint64_t now, struct wm_msg *msg);

/* Writes the header of a message whose body follows it */
void wm_header(uint8_t header[WM_HEADER], uint8_t type, uint16_t id, uint16_t size);

/* data is header and body, and stays until the last chunk */
struct wm_tx {
    const uint8_t *data;
    size_t size, off;
    uint8_t next;
};
void wm_tx_init(struct wm_tx *tx, const uint8_t *data, size_t size);
/* The length of the next chunk, 0 when there is none left. The MTU may change on the way. */
size_t wm_tx_next(struct wm_tx *tx, unsigned mtu, uint8_t chunk[WM_CHUNK_MAX]);

/* A value of the file data characteristic */
struct wm_data {
    uint32_t transfer, offset;
    const uint8_t *bytes;
    size_t size;
};
bool wm_data_read(const uint8_t *value, size_t n, struct wm_data *data);

#ifdef __cplusplus
}
#endif
#endif

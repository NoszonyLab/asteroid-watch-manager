/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "wm_frame.h"

#include <string.h>

#define FIRST 0x80

void wm_rx_init(struct wm_rx *rx, uint8_t *buf, size_t cap)
{
    memset(rx, 0, sizeof(*rx));
    rx->buf = buf;
    rx->cap = cap;
}

void wm_rx_reset(struct wm_rx *rx)
{
    rx->open = false;
    rx->len = 0;
}

static size_t whole(const struct wm_rx *rx)
{
    return WM_HEADER + (size_t)(rx->buf[0] | rx->buf[1] << 8);
}

int wm_rx_feed(struct wm_rx *rx, const uint8_t *value, size_t n, uint64_t now, struct wm_msg *msg)
{
    if (rx->open && now - rx->last > WM_RX_TIMEOUT_MS)
        wm_rx_reset(rx);
    if (n < 2 || n > WM_CHUNK_MAX)
        goto drop;

    uint8_t control = *value++;
    n--;
    if (control & FIRST) {
        wm_rx_reset(rx);
        if (control != FIRST || n < WM_HEADER || rx->cap < WM_HEADER)
            goto drop;
        memcpy(rx->buf, value, WM_HEADER);
        if (whole(rx) > rx->cap)
            goto drop;
        rx->open = true;
        rx->next = 0;
    }
    if (!rx->open || (control & 0x7f) != rx->next || n > whole(rx) - rx->len)
        goto drop;
    memcpy(rx->buf + rx->len, value, n);
    rx->len += n;
    rx->next = (rx->next + 1) & 0x7f;
    rx->last = now;
    if (rx->len < whole(rx))
        return 0;

    msg->type = rx->buf[2];
    msg->id = (uint16_t)(rx->buf[3] | rx->buf[4] << 8);
    msg->body = rx->buf + WM_HEADER;
    msg->size = rx->len - WM_HEADER;
    wm_rx_reset(rx);
    return 1;

drop:
    wm_rx_reset(rx);
    return -1;
}

void wm_header(uint8_t header[WM_HEADER], uint8_t type, uint16_t id, uint16_t size)
{
    header[0] = (uint8_t)size;
    header[1] = (uint8_t)(size >> 8);
    header[2] = type;
    header[3] = (uint8_t)id;
    header[4] = (uint8_t)(id >> 8);
}

void wm_tx_init(struct wm_tx *tx, const uint8_t *data, size_t size)
{
    tx->data = data;
    tx->size = size;
    tx->off = 0;
    tx->next = 0;
}

size_t wm_tx_next(struct wm_tx *tx, unsigned mtu, uint8_t chunk[WM_CHUNK_MAX])
{
    size_t room = mtu < WM_MTU_MIN ? WM_MTU_MIN - 3 : mtu - 3;
    size_t left = tx->size - tx->off;

    if (left == 0)
        return 0;
    if (room > WM_CHUNK_MAX)
        room = WM_CHUNK_MAX;
    if (left > room - 1)
        left = room - 1;
    chunk[0] = (tx->off == 0 ? FIRST : 0) | tx->next;
    memcpy(chunk + 1, tx->data + tx->off, left);
    tx->off += left;
    tx->next = (tx->next + 1) & 0x7f;
    return left + 1;
}

static uint32_t le32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

bool wm_data_read(const uint8_t *value, size_t n, struct wm_data *data)
{
    if (n <= WM_DATA_HEADER || n > WM_CHUNK_MAX)
        return false;
    data->transfer = le32(value);
    data->offset = le32(value + 4);
    data->bytes = value + WM_DATA_HEADER;
    data->size = n - WM_DATA_HEADER;
    return true;
}

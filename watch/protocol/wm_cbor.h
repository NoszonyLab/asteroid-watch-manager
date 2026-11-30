/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The part of CBOR that docs/protocol.md allows. No allocation; a reader points into the caller's bytes. */
#ifndef WM_CBOR_H
#define WM_CBOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WM_CBOR_DEPTH 8

enum wm_type { WM_NULL, WM_BOOL, WM_INT, WM_BYTES, WM_TEXT, WM_ARRAY, WM_MAP };

/* Text is not terminated, but holds no NUL. count is the number of elements, or of pairs. */
struct wm_value {
    enum wm_type type;
    bool b;
    int64_t i;
    const uint8_t *s;
    size_t n;
    size_t count;
    const uint8_t *in; /* first element */
    const uint8_t *end;
};

/* Checks the whole body; only then are the values below it safe to read. *map is the outer map. */
bool wm_cbor_read(const uint8_t *data, size_t size, struct wm_value *map);

/* Go through the elements of an array or the pairs of a map (key NULL for an array):
 *     struct wm_iter it = wm_iter(&value);
 *     while (wm_next(&it, &key, &element)) */
struct wm_iter {
    const uint8_t *p, *end;
    size_t left;
    bool map;
};
struct wm_iter wm_iter(const struct wm_value *v);
bool wm_next(struct wm_iter *it, struct wm_value *key, struct wm_value *v);

/* False when there is no such key, or (in the typed ones) the value has another type. Outputs are then left alone. */
bool wm_get(const struct wm_value *map, const char *key, struct wm_value *v);
bool wm_get_bool(const struct wm_value *map, const char *key, bool *b);
bool wm_get_int(const struct wm_value *map, const char *key, int64_t *i);
bool wm_get_text(const struct wm_value *map, const char *key, const char **s, size_t *n);
bool wm_get_bytes(const struct wm_value *map, const char *key, const uint8_t **s, size_t *n);
bool wm_is(const struct wm_value *text, const char *s);
bool wm_utf8(const uint8_t *s, size_t n);

/* Writer into the caller's buffer. Once something does not fit, failed is set and nothing more is written. */
struct wm_writer {
    uint8_t *buf;
    size_t cap, len;
    bool failed;
};
void wm_writer(struct wm_writer *w, uint8_t *buf, size_t cap);
void wm_put_null(struct wm_writer *w);
void wm_put_bool(struct wm_writer *w, bool b);
void wm_put_int(struct wm_writer *w, int64_t i);
void wm_put_bytes(struct wm_writer *w, const void *s, size_t n);
void wm_put_text(struct wm_writer *w, const char *s);
void wm_put_textn(struct wm_writer *w, const char *s, size_t n);
void wm_put_array(struct wm_writer *w, size_t count);
void wm_put_map(struct wm_writer *w, size_t pairs);

#ifdef __cplusplus
}
#endif
#endif

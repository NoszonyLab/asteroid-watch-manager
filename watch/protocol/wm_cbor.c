/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "wm_cbor.h"

#include <string.h>

static bool head(const uint8_t **p, const uint8_t *end, unsigned *major, unsigned *info, uint64_t *value)
{
    size_t size;

    if (*p == end)
        return false;
    *major = **p >> 5;
    *info = **p & 31;
    (*p)++;
    if (*info < 24) {
        *value = *info;
        return true;
    }
    if (*info > 27)
        return false;
    size = (size_t)1 << (*info - 24);
    if ((size_t)(end - *p) < size)
        return false;
    *value = 0;
    while (size--)
        *value = *value << 8 | *(*p)++;
    return true;
}

/* Reads a value; *p is then behind it, or behind the head of an array or a map */
static bool value(const uint8_t **p, const uint8_t *end, struct wm_value *v)
{
    unsigned major, info;
    uint64_t n;

    memset(v, 0, sizeof(*v));
    if (!head(p, end, &major, &info, &n))
        return false;
    switch (major) {
    case 0:
    case 1:
        if (n > INT64_MAX)
            return false;
        v->type = WM_INT;
        v->i = major ? -1 - (int64_t)n : (int64_t)n;
        return true;
    case 2:
    case 3:
        if (n > (size_t)(end - *p))
            return false;
        v->type = major == 2 ? WM_BYTES : WM_TEXT;
        v->s = *p;
        v->n = (size_t)n;
        *p += n;
        return true;
    case 4:
    case 5:
        /* An element takes at least a byte, so a count that passes cannot overflow either */
        if (n > (size_t)(end - *p) / (major - 3))
            return false;
        v->type = major == 4 ? WM_ARRAY : WM_MAP;
        v->count = (size_t)n;
        v->in = *p;
        v->end = end;
        return true;
    case 7:
        if (info < 20 || info > 22)
            return false;
        v->type = info == 22 ? WM_NULL : WM_BOOL;
        v->b = info == 21;
        return true;
    default:
        return false;
    }
}

bool wm_utf8(const uint8_t *s, size_t n)
{
    const uint8_t *end = s + n;

    while (s < end) {
        uint32_t c = *s++, least;
        int more;

        if (c == 0)
            return false;
        if (c < 0x80)
            continue;
        if (c >= 0xc2 && c <= 0xdf)
            more = 1, c &= 0x1f, least = 0x80;
        else if (c >= 0xe0 && c <= 0xef)
            more = 2, c &= 0x0f, least = 0x800;
        else if (c >= 0xf0 && c <= 0xf4)
            more = 3, c &= 0x07, least = 0x10000;
        else
            return false;
        if (end - s < more)
            return false;
        while (more--) {
            if ((*s & 0xc0) != 0x80)
                return false;
            c = c << 6 | (*s++ & 0x3f);
        }
        if (c < least || c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff))
            return false;
    }
    return true;
}

static bool same(const struct wm_value *a, const struct wm_value *b)
{
    return a->n == b->n && memcmp(a->s, b->s, a->n) == 0;
}

/* Skips what is inside an array or a map; the bytes were checked before, or are by the caller */
static bool check(const uint8_t **p, const uint8_t *end, int depth)
{
    struct wm_value v, key;

    if (!value(p, end, &v))
        return false;
    if (v.type == WM_TEXT)
        return wm_utf8(v.s, v.n);
    if (v.type != WM_ARRAY && v.type != WM_MAP)
        return true;
    if (depth == WM_CBOR_DEPTH)
        return false;
    for (size_t i = 0; i < v.count; i++) {
        if (v.type == WM_MAP) {
            if (!value(p, end, &key) || key.type != WM_TEXT || !wm_utf8(key.s, key.n))
                return false;
            /* The pairs before this one are checked already */
            const uint8_t *q = v.in;
            for (size_t j = 0; j < i; j++) {
                struct wm_value other;
                if (!value(&q, end, &other) || same(&other, &key))
                    return false;
                struct wm_value skipped;
                size_t open = 1;
                while (open--) {
                    if (!value(&q, end, &skipped))
                        return false;
                    if (skipped.type == WM_ARRAY)
                        open += skipped.count;
                    else if (skipped.type == WM_MAP)
                        open += 2 * skipped.count;
                }
            }
        }
        if (!check(p, end, depth + 1))
            return false;
    }
    return true;
}

bool wm_cbor_read(const uint8_t *data, size_t size, struct wm_value *map)
{
    const uint8_t *p = data, *end = data + size;

    if (size == 0 || !check(&p, end, 0) || p != end)
        return false;
    p = data;
    return value(&p, end, map) && map->type == WM_MAP;
}

struct wm_iter wm_iter(const struct wm_value *v)
{
    struct wm_iter it = { v->in, v->end, 0, v->type == WM_MAP };

    if (v->type == WM_ARRAY || v->type == WM_MAP)
        it.left = v->count;
    return it;
}

bool wm_next(struct wm_iter *it, struct wm_value *key, struct wm_value *v)
{
    struct wm_value inner;
    size_t open = 0;

    if (it->left == 0)
        return false;
    it->left--;
    if (it->map) {
        if (!value(&it->p, it->end, &inner))
            return false;
        if (key)
            *key = inner;
    }
    if (!value(&it->p, it->end, v))
        return false;
    if (v->type == WM_ARRAY)
        open = v->count;
    else if (v->type == WM_MAP)
        open = 2 * v->count;
    while (open--) {
        if (!value(&it->p, it->end, &inner))
            return false;
        if (inner.type == WM_ARRAY)
            open += inner.count;
        else if (inner.type == WM_MAP)
            open += 2 * inner.count;
    }
    return true;
}

bool wm_is(const struct wm_value *text, const char *s)
{
    return text->type == WM_TEXT && text->n == strlen(s) && memcmp(text->s, s, text->n) == 0;
}

bool wm_get(const struct wm_value *map, const char *key, struct wm_value *v)
{
    struct wm_iter it = wm_iter(map);
    struct wm_value k, found;

    if (!it.map)
        return false;
    while (wm_next(&it, &k, &found)) {
        if (wm_is(&k, key)) {
            *v = found;
            return true;
        }
    }
    return false;
}

bool wm_get_bool(const struct wm_value *map, const char *key, bool *b)
{
    struct wm_value v;

    if (!wm_get(map, key, &v) || v.type != WM_BOOL)
        return false;
    *b = v.b;
    return true;
}

bool wm_get_int(const struct wm_value *map, const char *key, int64_t *i)
{
    struct wm_value v;

    if (!wm_get(map, key, &v) || v.type != WM_INT)
        return false;
    *i = v.i;
    return true;
}

bool wm_get_text(const struct wm_value *map, const char *key, const char **s, size_t *n)
{
    struct wm_value v;

    if (!wm_get(map, key, &v) || v.type != WM_TEXT)
        return false;
    *s = (const char *)v.s;
    *n = v.n;
    return true;
}

bool wm_get_bytes(const struct wm_value *map, const char *key, const uint8_t **s, size_t *n)
{
    struct wm_value v;

    if (!wm_get(map, key, &v) || v.type != WM_BYTES)
        return false;
    *s = v.s;
    *n = v.n;
    return true;
}

void wm_writer(struct wm_writer *w, uint8_t *buf, size_t cap)
{
    w->buf = buf;
    w->cap = cap;
    w->len = 0;
    w->failed = false;
}

static void put(struct wm_writer *w, const void *s, size_t n)
{
    if (w->failed || n > w->cap - w->len) {
        w->failed = true;
        return;
    }
    if (n)
        memcpy(w->buf + w->len, s, n);
    w->len += n;
}

static void put_head(struct wm_writer *w, unsigned major, uint64_t n)
{
    uint8_t b[9];
    int size = n < 24 ? 0 : n <= 0xff ? 1 : n <= 0xffff ? 2 : n <= 0xffffffff ? 4 : 8;

    b[0] = (uint8_t)(major << 5 | (size == 0 ? n : size == 1 ? 24 : size == 2 ? 25 : size == 4 ? 26 : 27));
    for (int i = size; i > 0; i--, n >>= 8)
        b[i] = n & 0xff;
    put(w, b, 1 + (size_t)size);
}

void wm_put_null(struct wm_writer *w)
{
    put(w, "\xf6", 1);
}

void wm_put_bool(struct wm_writer *w, bool b)
{
    put(w, b ? "\xf5" : "\xf4", 1);
}

void wm_put_int(struct wm_writer *w, int64_t i)
{
    put_head(w, i < 0 ? 1 : 0, (uint64_t)(i < 0 ? -1 - i : i));
}

void wm_put_bytes(struct wm_writer *w, const void *s, size_t n)
{
    put_head(w, 2, n);
    put(w, s, n);
}

void wm_put_textn(struct wm_writer *w, const char *s, size_t n)
{
    if (!wm_utf8((const uint8_t *)s, n)) {
        w->failed = true;
        return;
    }
    put_head(w, 3, n);
    put(w, s, n);
}

void wm_put_text(struct wm_writer *w, const char *s)
{
    wm_put_textn(w, s, strlen(s));
}

void wm_put_array(struct wm_writer *w, size_t count)
{
    put_head(w, 4, count);
}

void wm_put_map(struct wm_writer *w, size_t pairs)
{
    put_head(w, 5, pairs);
}

/* SPDX-License-Identifier: GPL-2.0-only */
#include "pon/buf.h"

#include <errno.h>
#include <string.h>

void pon_reader_init(pon_reader_t *r, const uint8_t *data, size_t len)
{
    r->data = data;
    r->len = data ? len : 0;
    r->pos = 0;
}

size_t pon_reader_rem(const pon_reader_t *r)
{
    if (!r || r->pos >= r->len)
        return 0;
    return r->len - r->pos;
}

bool pon_read_u8(pon_reader_t *r, uint8_t *out)
{
    if (pon_reader_rem(r) < 1)
        return false;
    if (out)
        *out = r->data[r->pos];
    r->pos += 1;
    return true;
}

bool pon_read_be16(pon_reader_t *r, uint16_t *out)
{
    if (pon_reader_rem(r) < 2)
        return false;
    if (out) {
        *out = (uint16_t)(((uint16_t)r->data[r->pos] << 8) |
                          (uint16_t)r->data[r->pos + 1]);
    }
    r->pos += 2;
    return true;
}

bool pon_read_be32(pon_reader_t *r, uint32_t *out)
{
    if (pon_reader_rem(r) < 4)
        return false;
    if (out) {
        *out = ((uint32_t)r->data[r->pos] << 24) |
               ((uint32_t)r->data[r->pos + 1] << 16) |
               ((uint32_t)r->data[r->pos + 2] << 8) |
               (uint32_t)r->data[r->pos + 3];
    }
    r->pos += 4;
    return true;
}

bool pon_read_bytes(pon_reader_t *r, void *out, size_t n)
{
    if (pon_reader_rem(r) < n)
        return false;
    if (out && n > 0)
        memcpy(out, r->data + r->pos, n);
    r->pos += n;
    return true;
}

const uint8_t *pon_read_slice(pon_reader_t *r, size_t n)
{
    const uint8_t *ptr;

    if (pon_reader_rem(r) < n)
        return NULL;
    ptr = r->data + r->pos;
    r->pos += n;
    return ptr;
}

void pon_writer_init(pon_writer_t *w, uint8_t *buf, size_t cap)
{
    w->data = buf;
    w->cap = buf ? cap : 0;
    w->len = 0;
    w->overflow = false;
}

static bool writer_reserve(pon_writer_t *w, size_t n)
{
    if (!w || w->overflow || n > w->cap - w->len) {
        if (w)
            w->overflow = true;
        return false;
    }
    return true;
}

bool pon_write_u8(pon_writer_t *w, uint8_t v)
{
    if (!writer_reserve(w, 1))
        return false;
    w->data[w->len++] = v;
    return true;
}

bool pon_write_be16(pon_writer_t *w, uint16_t v)
{
    if (!writer_reserve(w, 2))
        return false;
    w->data[w->len++] = (uint8_t)(v >> 8);
    w->data[w->len++] = (uint8_t)(v & 0xFFu);
    return true;
}

bool pon_write_be32(pon_writer_t *w, uint32_t v)
{
    if (!writer_reserve(w, 4))
        return false;
    w->data[w->len++] = (uint8_t)((v >> 24) & 0xFFu);
    w->data[w->len++] = (uint8_t)((v >> 16) & 0xFFu);
    w->data[w->len++] = (uint8_t)((v >> 8) & 0xFFu);
    w->data[w->len++] = (uint8_t)(v & 0xFFu);
    return true;
}

bool pon_write_bytes(pon_writer_t *w, const void *src, size_t n)
{
    if (!writer_reserve(w, n))
        return false;
    if (n > 0) {
        if (!src) {
            w->overflow = true;
            return false;
        }
        memcpy(w->data + w->len, src, n);
        w->len += n;
    }
    return true;
}

bool pon_write_zeros(pon_writer_t *w, size_t n)
{
    if (!writer_reserve(w, n))
        return false;
    if (n > 0) {
        memset(w->data + w->len, 0, n);
        w->len += n;
    }
    return true;
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

int pon_hex_decode(const char *hex, uint8_t *out, size_t max_out)
{
    size_t slen, nbytes, i;

    if (!hex)
        return -EINVAL;
    slen = strlen(hex);
    if ((slen & 1u) != 0)
        return -EINVAL;
    nbytes = slen / 2;
    if (nbytes > max_out)
        return -ENOSPC;
    if (nbytes > 0 && !out)
        return -EINVAL;

    for (i = 0; i < nbytes; i++) {
        int hi = hex_nibble(hex[i * 2]);
        int lo = hex_nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0)
            return -EINVAL;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return (int)nbytes;
}

void pon_hex_encode(const uint8_t *in, size_t len, char *out)
{
    static const char digits[] = "0123456789abcdef";
    size_t i;

    if (!out)
        return;
    for (i = 0; i < len; i++) {
        out[i * 2] = digits[(in[i] >> 4) & 0x0Fu];
        out[i * 2 + 1] = digits[in[i] & 0x0Fu];
    }
    out[len * 2] = '\0';
}

void pon_fixed_width_left(const uint8_t *src, size_t src_len, uint8_t *dst, size_t width)
{
    size_t copied = (src && src_len < width) ? src_len : (src ? width : 0);

    if (!dst)
        return;
    memset(dst, 0, width);
    if (copied > 0)
        memcpy(dst, src, copied);
}

void pon_fixed_width_right(const uint8_t *src, size_t src_len, uint8_t *dst, size_t width)
{
    size_t copied = (src && src_len < width) ? src_len : (src ? width : 0);

    if (!dst)
        return;
    memset(dst, 0, width);
    if (copied > 0)
        memcpy(dst + (width - copied), src, copied);
}

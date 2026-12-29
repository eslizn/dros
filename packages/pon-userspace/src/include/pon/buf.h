/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PON_BUF_H
#define PON_BUF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos;
} pon_reader_t;

typedef struct {
    uint8_t *data;
    size_t cap;
    size_t len;
    bool overflow;
} pon_writer_t;

void pon_reader_init(pon_reader_t *r, const uint8_t *data, size_t len);
size_t pon_reader_rem(const pon_reader_t *r);
bool pon_read_u8(pon_reader_t *r, uint8_t *out);
bool pon_read_be16(pon_reader_t *r, uint16_t *out);
bool pon_read_be32(pon_reader_t *r, uint32_t *out);
bool pon_read_bytes(pon_reader_t *r, void *out, size_t n);
const uint8_t *pon_read_slice(pon_reader_t *r, size_t n);

void pon_writer_init(pon_writer_t *w, uint8_t *buf, size_t cap);
bool pon_write_u8(pon_writer_t *w, uint8_t v);
bool pon_write_be16(pon_writer_t *w, uint16_t v);
bool pon_write_be32(pon_writer_t *w, uint32_t v);
bool pon_write_bytes(pon_writer_t *w, const void *src, size_t n);
bool pon_write_zeros(pon_writer_t *w, size_t n);

int pon_hex_decode(const char *hex, uint8_t *out, size_t max_out);
void pon_hex_encode(const uint8_t *in, size_t len, char *out);
void pon_fixed_width_left(const uint8_t *src, size_t src_len, uint8_t *dst, size_t width);
void pon_fixed_width_right(const uint8_t *src, size_t src_len, uint8_t *dst, size_t width);

#endif

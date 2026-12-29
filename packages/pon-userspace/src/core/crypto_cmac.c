/* SPDX-License-Identifier: GPL-2.0-only */
#include "pon/crypto_cmac.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>

static uint8_t gf_mul(uint8_t a, uint8_t b)
{
    uint8_t p = 0;
    int i;

    for (i = 0; i < 8; i++) {
        if (b & 1u)
            p ^= a;
        uint8_t hi = (uint8_t)(a & 0x80u);
        a = (uint8_t)(a << 1);
        if (hi)
            a ^= 0x1Bu;
        b >>= 1;
    }
    return p;
}

static uint8_t gf_inv(uint8_t x)
{
    uint8_t r = 1;
    uint8_t base = x;
    unsigned int exp = 254;

    if (x == 0)
        return 0;
    while (exp > 0) {
        if (exp & 1u)
            r = gf_mul(r, base);
        base = gf_mul(base, base);
        exp >>= 1;
    }
    return r;
}

static uint8_t rotl8(uint8_t v, unsigned int shift)
{
    return (uint8_t)((v << shift) | (v >> (8u - shift)));
}

static uint8_t aes_sbox(uint8_t x)
{
    uint8_t s = gf_inv(x);
    return (uint8_t)(s ^ rotl8(s, 1) ^ rotl8(s, 2) ^ rotl8(s, 3) ^ rotl8(s, 4) ^ 0x63u);
}

static uint8_t xtime(uint8_t x)
{
    return (uint8_t)((x << 1) ^ ((x & 0x80u) ? 0x1Bu : 0u));
}

static void aes128_expand_key(const uint8_t key[16], uint8_t rk[176])
{
    uint8_t rcon = 0x01u;
    size_t i;

    memcpy(rk, key, 16);
    for (i = 16; i < 176; i += 4) {
        uint8_t t[4];
        memcpy(t, rk + i - 4, 4);
        if ((i % 16) == 0) {
            uint8_t first = t[0];
            t[0] = (uint8_t)(aes_sbox(t[1]) ^ rcon);
            t[1] = aes_sbox(t[2]);
            t[2] = aes_sbox(t[3]);
            t[3] = aes_sbox(first);
            rcon = xtime(rcon);
        }
        rk[i + 0] = (uint8_t)(rk[i - 16 + 0] ^ t[0]);
        rk[i + 1] = (uint8_t)(rk[i - 16 + 1] ^ t[1]);
        rk[i + 2] = (uint8_t)(rk[i - 16 + 2] ^ t[2]);
        rk[i + 3] = (uint8_t)(rk[i - 16 + 3] ^ t[3]);
    }
}

static void add_round_key(uint8_t st[16], const uint8_t *rk)
{
    size_t i;

    for (i = 0; i < 16; i++)
        st[i] ^= rk[i];
}

static void sub_bytes(uint8_t st[16])
{
    size_t i;

    for (i = 0; i < 16; i++)
        st[i] = aes_sbox(st[i]);
}

static void shift_rows(uint8_t st[16])
{
    uint8_t tmp;

    /* Row 1: rotate left by 1 */
    tmp = st[1];
    st[1] = st[5];
    st[5] = st[9];
    st[9] = st[13];
    st[13] = tmp;

    /* Row 2: rotate left by 2 */
    tmp = st[2];
    st[2] = st[10];
    st[10] = tmp;
    tmp = st[6];
    st[6] = st[14];
    st[14] = tmp;

    /* Row 3: rotate left by 3 (right by 1) */
    tmp = st[15];
    st[15] = st[11];
    st[11] = st[7];
    st[7] = st[3];
    st[3] = tmp;
}

static void mix_columns(uint8_t st[16])
{
    size_t c;

    for (c = 0; c < 16; c += 4) {
        uint8_t a0 = st[c + 0];
        uint8_t a1 = st[c + 1];
        uint8_t a2 = st[c + 2];
        uint8_t a3 = st[c + 3];
        uint8_t t = (uint8_t)(a0 ^ a1 ^ a2 ^ a3);
        st[c + 0] = (uint8_t)(a0 ^ t ^ xtime((uint8_t)(a0 ^ a1)));
        st[c + 1] = (uint8_t)(a1 ^ t ^ xtime((uint8_t)(a1 ^ a2)));
        st[c + 2] = (uint8_t)(a2 ^ t ^ xtime((uint8_t)(a2 ^ a3)));
        st[c + 3] = (uint8_t)(a3 ^ t ^ xtime((uint8_t)(a3 ^ a0)));
    }
}

void pon_aes128_encrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
    uint8_t rk[176];
    uint8_t st[16];
    int round;

    aes128_expand_key(key, rk);
    memcpy(st, in, 16);
    add_round_key(st, rk);

    for (round = 1; round <= 9; round++) {
        sub_bytes(st);
        shift_rows(st);
        mix_columns(st);
        add_round_key(st, rk + (size_t)round * 16u);
    }

    sub_bytes(st);
    shift_rows(st);
    add_round_key(st, rk + 160u);
    memcpy(out, st, 16);
}

static void cmac_left_shift(const uint8_t in[16], uint8_t out[16])
{
    uint8_t carry = 0;
    int i;

    for (i = 15; i >= 0; i--) {
        uint8_t next_carry = (uint8_t)((in[i] & 0x80u) ? 1u : 0u);
        out[i] = (uint8_t)((in[i] << 1) | carry);
        carry = next_carry;
    }
}

static void cmac_subkey(const uint8_t in[16], uint8_t out[16])
{
    cmac_left_shift(in, out);
    if (in[0] & 0x80u)
        out[15] ^= 0x87u;
}

void pon_aes128_cmac(const uint8_t key[16], const uint8_t *msg, size_t msg_len, uint8_t mac_out[16])
{
    uint8_t zeros[16] = {0};
    uint8_t L[16], k1[16], k2[16];
    uint8_t x[16] = {0};
    uint8_t y[16];
    uint8_t last[16] = {0};
    size_t nblocks, i, j;
    bool complete;

    pon_aes128_encrypt_block(key, zeros, L);
    cmac_subkey(L, k1);
    cmac_subkey(k1, k2);

    if (msg_len == 0) {
        nblocks = 1;
        complete = false;
    } else {
        nblocks = (msg_len + 15u) / 16u;
        complete = (msg_len % 16u) == 0;
    }

    for (i = 0; i + 1 < nblocks; i++) {
        for (j = 0; j < 16; j++)
            y[j] = (uint8_t)(x[j] ^ msg[i * 16u + j]);
        pon_aes128_encrypt_block(key, y, x);
    }

    if (complete) {
        size_t off = (nblocks - 1u) * 16u;
        for (j = 0; j < 16; j++)
            last[j] = (uint8_t)(msg[off + j] ^ k1[j]);
    } else {
        size_t off = (nblocks - 1u) * 16u;
        size_t rem = msg_len - off;
        if (rem > 0 && msg)
            memcpy(last, msg + off, rem);
        last[rem] = 0x80u;
        for (j = 0; j < 16; j++)
            last[j] ^= k2[j];
    }

    for (j = 0; j < 16; j++)
        y[j] = (uint8_t)(x[j] ^ last[j]);
    pon_aes128_encrypt_block(key, y, mac_out);
}

int pon_fill_random(uint8_t *buf, size_t len)
{
    int fd;
    size_t done = 0;

    if (len == 0)
        return 0;
    if (!buf)
        return -EINVAL;

    fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -errno;

    while (done < len) {
        ssize_t n = read(fd, buf + done, len - done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            int err = -errno;
            close(fd);
            return err;
        }
        if (n == 0) {
            close(fd);
            return -EIO;
        }
        done += (size_t)n;
    }

    close(fd);
    return 0;
}

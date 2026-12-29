/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PON_CRYPTO_CMAC_H
#define PON_CRYPTO_CMAC_H

#include <stddef.h>
#include <stdint.h>

void pon_aes128_encrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
void pon_aes128_cmac(const uint8_t key[16], const uint8_t *msg, size_t msg_len, uint8_t mac_out[16]);
int pon_fill_random(uint8_t *buf, size_t len);

#endif

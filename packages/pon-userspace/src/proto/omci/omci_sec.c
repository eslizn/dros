/* SPDX-License-Identifier: GPL-2.0-only */
#include "omci_internal.h"

#include <errno.h>
#include <string.h>

#include "pon/crypto_cmac.h"

/* Class 332 authentication uses this fixed AES-CMAC-128 key. */
static const uint8_t OMCI_ENHANCED_PSK[16] = {
	0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
	0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x00,
};

/* The MSK name derivation appends this fixed peer identity. */
static const uint8_t OMCI_MSK_NAME_IDENTITY[16] = {
	0x31, 0x41, 0x59, 0x26, 0x53, 0x58, 0x97, 0x93,
	0x31, 0x41, 0x59, 0x26, 0x53, 0x58, 0x97, 0x93,
};

void omci_sec_onu_challenge(const uint8_t olt_challenge[16],
			    const uint8_t random_bytes[16],
			    uint8_t out_challenge[16])
{
	size_t i;

	for (i = 0u; i < 16u; i++) {
		/* Challenge bytes use modulo-256 addition. */
		out_challenge[i] = (uint8_t)(olt_challenge[i] + random_bytes[i]);
	}
}

int omci_sec_auth_result(const uint8_t olt_challenges[][16],
			 const uint8_t onu_challenges[][16],
			 size_t count,
			 const uint8_t identity[8],
			 bool olt_first,
			 uint8_t out[16])
{
	uint8_t msg[1u + (OMCI_MAX_CHALLENGES * 32u) + 8u];
	size_t pos = 0u;
	size_t i;

	if (!olt_challenges || !onu_challenges || !identity || !out)
		return -EINVAL;
	if (count == 0u || count > OMCI_MAX_CHALLENGES)
		return -EINVAL;

	/*
	 * Class 332 produces one 128-bit authentication result. The direction
	 * selects challenge concatenation order: OLT|ONU for the ONU result and
	 * ONU|OLT for OLT verification. Selected crypto 1 is AES-CMAC-128.
	 */
	msg[pos++] = 1u;
	if (olt_first) {
		for (i = 0u; i < count; i++) {
			memcpy(&msg[pos], olt_challenges[i], 16u);
			pos += 16u;
		}
		for (i = 0u; i < count; i++) {
			memcpy(&msg[pos], onu_challenges[i], 16u);
			pos += 16u;
		}
	} else {
		for (i = 0u; i < count; i++) {
			memcpy(&msg[pos], onu_challenges[i], 16u);
			pos += 16u;
		}
		for (i = 0u; i < count; i++) {
			memcpy(&msg[pos], olt_challenges[i], 16u);
			pos += 16u;
		}
	}
	memcpy(&msg[pos], identity, 8u);
	pos += 8u;

	pon_aes128_cmac(OMCI_ENHANCED_PSK, msg, pos, out);
	return 0;
}

static int session_value(const uint8_t olt_challenges[][16],
			 const uint8_t onu_challenges[][16],
			 size_t count,
			 const uint8_t *identity,
			 size_t identity_len,
			 uint8_t out[16])
{
	uint8_t msg[(OMCI_MAX_CHALLENGES * 32u) + 16u];
	size_t pos = 0u;
	size_t i;

	if (!olt_challenges || !onu_challenges || !out)
		return -EINVAL;
	if (count == 0u || count > OMCI_MAX_CHALLENGES || identity_len > 16u)
		return -EINVAL;

	for (i = 0u; i < count; i++) {
		memcpy(&msg[pos], olt_challenges[i], 16u);
		pos += 16u;
	}
	for (i = 0u; i < count; i++) {
		memcpy(&msg[pos], onu_challenges[i], 16u);
		pos += 16u;
	}
	if (identity_len > 0u) {
		memcpy(&msg[pos], identity, identity_len);
		pos += identity_len;
	}

	pon_aes128_cmac(OMCI_ENHANCED_PSK, msg, pos, out);
	return 0;
}

int omci_sec_msk(const uint8_t olt_challenges[][16],
		 const uint8_t onu_challenges[][16],
		 size_t count,
		 uint8_t out[16])
{
	return session_value(olt_challenges, onu_challenges, count, NULL, 0u, out);
}

int omci_sec_msk_name(const uint8_t olt_challenges[][16],
		      const uint8_t onu_challenges[][16],
		      size_t count,
		      uint8_t out[16])
{
	return session_value(olt_challenges, onu_challenges, count,
			     OMCI_MSK_NAME_IDENTITY, sizeof(OMCI_MSK_NAME_IDENTITY), out);
}

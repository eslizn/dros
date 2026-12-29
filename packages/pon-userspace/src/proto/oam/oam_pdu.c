/* SPDX-License-Identifier: GPL-2.0-only */
#include "oam_internal.h"

#include <errno.h>

#include "pon/buf.h"

static const uint8_t SLOW_PROTOCOLS_MULTICAST[6] = {
	0x01, 0x80, 0xc2, 0x00, 0x00, 0x02,
};

int oam_pdu_parse(const uint8_t *frame, size_t len, oam_pdu_t *out,
		  const char **err_out)
{
	pon_reader_t r;
	uint16_t ethertype = 0u;
	uint8_t subtype = 0u;
	uint16_t flags = 0u;
	uint8_t code = 0u;

	if (!frame || !out) {
		if (err_out)
			*err_out = "null OAMPDU buffer";
		return -EINVAL;
	}
	if (len < OAM_HEADER_LEN) {
		if (err_out)
			*err_out = "OAMPDU is shorter than its header";
		return -EBADMSG;
	}

	pon_reader_init(&r, frame, len);
	(void)pon_read_slice(&r, 12u);
	if (!pon_read_be16(&r, &ethertype) || ethertype != OAM_ETHER_TYPE_SLOW_PROTOCOLS) {
		if (err_out)
			*err_out = "OAMPDU has an unexpected EtherType";
		return -EBADMSG;
	}
	if (!pon_read_u8(&r, &subtype) || subtype != OAM_SUBTYPE) {
		if (err_out)
			*err_out = "slow-protocol frame is not an OAMPDU";
		return -EBADMSG;
	}
	(void)pon_read_be16(&r, &flags);
	if (!pon_read_u8(&r, &code)) {
		if (err_out)
			*err_out = "OAMPDU is shorter than its header";
		return -EBADMSG;
	}

	out->code = code;
	out->payload = frame + r.pos;
	out->payload_len = len - r.pos;
	return 0;
}

int oam_pdu_build(const uint8_t source_mac[6], uint16_t flags, uint8_t code,
		  const uint8_t *payload, size_t payload_len,
		  uint8_t *out, size_t out_cap, size_t *out_len)
{
	pon_writer_t w;

	if (!source_mac || !out || (!payload && payload_len > 0u))
		return -EINVAL;
	if (out_cap < OAM_MIN_ETH_FRAME_LEN || out_cap < OAM_HEADER_LEN + payload_len)
		return -ENOBUFS;

	pon_writer_init(&w, out, out_cap);
	(void)pon_write_bytes(&w, SLOW_PROTOCOLS_MULTICAST, 6u);
	(void)pon_write_bytes(&w, source_mac, 6u);
	(void)pon_write_be16(&w, OAM_ETHER_TYPE_SLOW_PROTOCOLS);
	(void)pon_write_u8(&w, OAM_SUBTYPE);
	(void)pon_write_be16(&w, flags);
	(void)pon_write_u8(&w, code);
	if (payload_len > 0u)
		(void)pon_write_bytes(&w, payload, payload_len);
	if (w.len < OAM_MIN_ETH_FRAME_LEN)
		(void)pon_write_zeros(&w, OAM_MIN_ETH_FRAME_LEN - w.len);
	if (w.overflow)
		return -ENOBUFS;
	if (out_len)
		*out_len = w.len;
	return 0;
}

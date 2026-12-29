/* SPDX-License-Identifier: GPL-2.0-only */
#include "oam_internal.h"

#include <errno.h>
#include <string.h>

#include "pon/buf.h"

#define INFO_END    0x00u
#define INFO_LOCAL  0x01u
#define INFO_REMOTE 0x02u
#define INFO_ORG    0xfeu
#define INFO_LEN    16u

void oam_ieee_init(oam_ieee_session_t *sess)
{
	if (!sess)
		return;
	sess->revision = 1u;
	sess->information_rx = 0u;
	sess->event_rx = 0u;
}

static void write_local_info(pon_writer_t *w, uint16_t revision, const uint8_t source_mac[6])
{
	(void)pon_write_u8(w, INFO_LOCAL);
	(void)pon_write_u8(w, INFO_LEN);
	(void)pon_write_u8(w, 1u);
	(void)pon_write_be16(w, revision);
	(void)pon_write_u8(w, 0u);
	/* Passive mode advertises Link Event support. */
	(void)pon_write_u8(w, 0x08u);
	(void)pon_write_be16(w, 1500u);
	(void)pon_write_bytes(w, source_mac, 3u);
	(void)pon_write_zeros(w, 4u);
}

int oam_ieee_handle_information(oam_ieee_session_t *sess,
				const uint8_t *payload, size_t payload_len,
				const uint8_t source_mac[6],
				const pon_oam_config_t *cfg,
				oam_ctc_session_t *ctc,
				uint8_t *out, size_t out_cap, size_t *out_len,
				const char **err_out)
{
	size_t offset = 0u;
	bool has_remote = false;
	uint8_t remote_info[INFO_LEN];
	bool has_ctc = false;
	uint8_t ctc_resp[256];
	size_t ctc_resp_len = 0u;
	pon_writer_t w;

	if (!sess || !payload || !source_mac || !cfg || !ctc || !out) {
		if (err_out)
			*err_out = "invalid information PDU argument";
		return -EINVAL;
	}
	sess->information_rx++;

	while (offset < payload_len) {
		uint8_t info_type = payload[offset];
		size_t length;

		if (info_type == INFO_END)
			break;
		if (offset + 2u > payload_len) {
			if (err_out)
				*err_out = "information TLV header is truncated";
			return -EBADMSG;
		}
		length = payload[offset + 1u];
		if (length < 2u || offset + length > payload_len) {
			if (err_out)
				*err_out = "information TLV has an invalid length";
			return -EBADMSG;
		}

		if (info_type == INFO_LOCAL && length == INFO_LEN) {
			memcpy(remote_info, payload + offset, INFO_LEN);
			has_remote = true;
		} else if (info_type == INFO_ORG && oam_ctc_enabled(cfg)) {
			int rc = oam_ctc_handle_info_tlv(ctc, payload + offset, length,
							 cfg, ctc_resp, sizeof(ctc_resp),
							 &ctc_resp_len, err_out);
			if (rc != 0)
				return rc;
			has_ctc = (ctc_resp_len > 0u);
		}
		offset += length;
	}

	if (!has_remote) {
		if (err_out)
			*err_out = "information PDU does not contain Local Information";
		return -EBADMSG;
	}

	pon_writer_init(&w, out, out_cap);
	write_local_info(&w, sess->revision, source_mac);
	(void)pon_write_u8(&w, INFO_REMOTE);
	(void)pon_write_bytes(&w, &remote_info[1], INFO_LEN - 1u);
	if (has_ctc)
		(void)pon_write_bytes(&w, ctc_resp, ctc_resp_len);
	(void)pon_write_u8(&w, INFO_END);
	if (w.overflow) {
		if (err_out)
			*err_out = "information response exceeds buffer";
		return -ENOBUFS;
	}
	if (out_len)
		*out_len = w.len;
	return 0;
}

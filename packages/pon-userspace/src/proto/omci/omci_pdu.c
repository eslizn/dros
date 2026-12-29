/* SPDX-License-Identifier: GPL-2.0-only */
#include "omci_internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "pon/buf.h"

uint16_t omci_attribute_bit(uint8_t index)
{
	if (index >= 1u && index <= 16u)
		return (uint16_t)(0x8000u >> (index - 1u));
	return 0u;
}

const char *omci_request_selector_name(const omci_request_t *req)
{
	if (!req)
		return "mask";
	if (req->action == OMCI_ACTION_GET_ALL_ALARMS_NEXT ||
	    req->action == OMCI_ACTION_MIB_UPLOAD_NEXT)
		return "sequence";
	return "mask";
}

size_t omci_request_get_capacity(const omci_request_t *req)
{
	if (req && req->encoding == OMCI_ENC_EXTENDED)
		return OMCI_EXTENDED_GET_VALUE_CAPACITY;
	return OMCI_BASELINE_VALUE_CAPACITY;
}

size_t omci_request_get_next_capacity(const omci_request_t *req)
{
	if (req && req->encoding == OMCI_ENC_EXTENDED)
		return OMCI_EXTENDED_GET_NEXT_CAPACITY;
	return OMCI_BASELINE_VALUE_CAPACITY;
}

static uint16_t read_be16_raw(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static void init_request_parts(omci_encoding_t enc, const uint8_t *frame,
			       const uint8_t *payload, size_t payload_len,
			       omci_request_t *out)
{
	out->encoding = enc;
	out->tci = read_be16_raw(&frame[0]);
	out->message_type = frame[2];
	out->action = (uint8_t)(frame[2] & 0x1fu);
	out->class_id = read_be16_raw(&frame[4]);
	out->entity_id = read_be16_raw(&frame[6]);
	out->payload = payload;
	out->payload_len = payload_len;
	if (payload_len >= 2u) {
		out->attribute_mask = read_be16_raw(payload);
		out->content = payload + 2u;
		out->content_len = payload_len - 2u;
	} else {
		out->attribute_mask = 0u;
		out->content = payload + payload_len;
		out->content_len = 0u;
	}
}

int omci_request_parse(const uint8_t *frame, size_t len, omci_request_t *out,
		       char *err, size_t err_cap)
{
	if (!frame || !out) {
		if (err && err_cap > 0u)
			snprintf(err, err_cap, "null OMCI frame");
		return -EINVAL;
	}
	if (len < 4u) {
		if (err && err_cap > 0u)
			snprintf(err, err_cap, "OMCI PDU is too short: %zu", len);
		return -EBADMSG;
	}

	if (frame[3] == OMCI_DEVICE_ID_BASELINE) {
		if (len != OMCI_BASELINE_LEN && len != OMCI_BASELINE_WITH_MIC_LEN) {
			if (err && err_cap > 0u)
				snprintf(err, err_cap, "invalid baseline length %zu", len);
			return -EBADMSG;
		}
		init_request_parts(OMCI_ENC_BASELINE, frame, frame + 8u, 32u, out);
		return 0;
	}

	if (frame[3] == OMCI_DEVICE_ID_EXTENDED) {
		size_t declared;
		size_t pdu_len;

		if (len < OMCI_EXTENDED_HEADER_LEN) {
			if (err && err_cap > 0u)
				snprintf(err, err_cap, "OMCI PDU is too short: %zu", len);
			return -EBADMSG;
		}
		declared = (size_t)read_be16_raw(&frame[8]);
		pdu_len = OMCI_EXTENDED_HEADER_LEN + declared;
		if (pdu_len > OMCI_EXTENDED_MAX_PDU_LEN ||
		    (len != pdu_len && len != pdu_len + 4u)) {
			if (err && err_cap > 0u)
				snprintf(err, err_cap,
					 "invalid extended length %zu, message contents declare %zu",
					 len, declared);
			return -EBADMSG;
		}
		init_request_parts(OMCI_ENC_EXTENDED, frame,
				   frame + OMCI_EXTENDED_HEADER_LEN, declared, out);
		return 0;
	}

	if (err && err_cap > 0u)
		snprintf(err, err_cap, "unsupported OMCI device id 0x%02x", frame[3]);
	return -EBADMSG;
}

static void write_baseline_header(const omci_request_t *req, omci_response_t *out)
{
	pon_writer_t w;

	memset(out->data, 0, OMCI_BASELINE_LEN);
	pon_writer_init(&w, out->data, OMCI_BASELINE_LEN);
	(void)pon_write_be16(&w, req->tci);
	(void)pon_write_u8(&w, (uint8_t)((req->message_type & 0x1fu) | 0x20u));
	(void)pon_write_u8(&w, OMCI_DEVICE_ID_BASELINE);
	(void)pon_write_be16(&w, req->class_id);
	(void)pon_write_be16(&w, req->entity_id);
	/* The baseline trailer carries the fixed message length 0x0028. */
	out->data[42] = 0x00u;
	out->data[43] = 0x28u;
	out->len = OMCI_BASELINE_LEN;
}

static int write_extended(const omci_request_t *req, const uint8_t *content,
			  size_t content_len, bool has_result, uint8_t result,
			  omci_response_t *out)
{
	pon_writer_t w;

	if (OMCI_EXTENDED_HEADER_LEN + content_len > sizeof(out->data))
		return -EMSGSIZE;
	pon_writer_init(&w, out->data, sizeof(out->data));
	(void)pon_write_be16(&w, req->tci);
	(void)pon_write_u8(&w, (uint8_t)((req->message_type & 0x1fu) | 0x20u));
	(void)pon_write_u8(&w, OMCI_DEVICE_ID_EXTENDED);
	(void)pon_write_be16(&w, req->class_id);
	(void)pon_write_be16(&w, req->entity_id);
	(void)pon_write_be16(&w, (uint16_t)content_len);
	if (content_len > 0u)
		(void)pon_write_bytes(&w, content, content_len);
	if (w.overflow)
		return -EMSGSIZE;
	out->len = w.len;
	out->has_result = has_result;
	out->result = result;
	return 0;
}

int omci_resp_result(const omci_request_t *req, uint8_t result, omci_response_t *out)
{
	if (!req || !out)
		return -EINVAL;

	if (req->encoding == OMCI_ENC_BASELINE) {
		write_baseline_header(req, out);
		out->data[8] = result;
		out->has_result = true;
		out->result = result;
		return 0;
	}

	{
		uint8_t content[7];
		size_t content_len = 1u;

		memset(content, 0, sizeof(content));
		content[0] = result;
		if (req->action == OMCI_ACTION_CREATE) {
			/* Create responses reserve the two-byte attribute execution mask. */
			content_len = 3u;
		} else if (req->action == OMCI_ACTION_GET ||
			   req->action == OMCI_ACTION_GET_CURRENT_DATA) {
			/* Get responses carry returned, optional, and execution masks. */
			content_len = 7u;
		} else if (req->action == OMCI_ACTION_SET &&
			   result == OMCI_RESULT_ATTRIBUTE_FAILED) {
			content[3] = (uint8_t)(req->attribute_mask >> 8);
			content[4] = (uint8_t)(req->attribute_mask & 0xffu);
			content_len = 5u;
		}
		return write_extended(req, content, content_len, true, result, out);
	}
}

int omci_resp_get_success(const omci_request_t *req, uint16_t returned_mask,
			  const uint8_t *values, size_t values_len, omci_response_t *out)
{
	if (!req || !out)
		return -EINVAL;
	if (values_len > omci_request_get_capacity(req))
		return -EMSGSIZE;

	if (req->encoding == OMCI_ENC_BASELINE) {
		write_baseline_header(req, out);
		out->data[8] = OMCI_RESULT_SUCCESS;
		out->data[9] = (uint8_t)(returned_mask >> 8);
		out->data[10] = (uint8_t)(returned_mask & 0xffu);
		if (values_len > 0u)
			memcpy(&out->data[11], values, values_len);
		out->has_result = true;
		out->result = OMCI_RESULT_SUCCESS;
		return 0;
	}

	{
		pon_writer_t w;

		if (OMCI_EXTENDED_HEADER_LEN + 7u + values_len > sizeof(out->data))
			return -EMSGSIZE;
		pon_writer_init(&w, out->data, sizeof(out->data));
		(void)pon_write_be16(&w, req->tci);
		(void)pon_write_u8(&w, (uint8_t)((req->message_type & 0x1fu) | 0x20u));
		(void)pon_write_u8(&w, OMCI_DEVICE_ID_EXTENDED);
		(void)pon_write_be16(&w, req->class_id);
		(void)pon_write_be16(&w, req->entity_id);
		(void)pon_write_be16(&w, (uint16_t)(7u + values_len));
		(void)pon_write_u8(&w, OMCI_RESULT_SUCCESS);
		(void)pon_write_be16(&w, returned_mask);
		/* G.988 reserves four bytes for optional-attribute and execution masks. */
		(void)pon_write_zeros(&w, 4u);
		if (values_len > 0u)
			(void)pon_write_bytes(&w, values, values_len);
		if (w.overflow)
			return -EMSGSIZE;
		out->len = w.len;
		out->has_result = true;
		out->result = OMCI_RESULT_SUCCESS;
		return 0;
	}
}

int omci_resp_get_next_success(const omci_request_t *req, uint16_t returned_mask,
			       const uint8_t *values, size_t values_len, omci_response_t *out)
{
	if (!req || !out)
		return -EINVAL;
	if (values_len > omci_request_get_next_capacity(req))
		return -EMSGSIZE;

	if (req->encoding == OMCI_ENC_BASELINE) {
		write_baseline_header(req, out);
		out->data[8] = OMCI_RESULT_SUCCESS;
		out->data[9] = (uint8_t)(returned_mask >> 8);
		out->data[10] = (uint8_t)(returned_mask & 0xffu);
		if (values_len > 0u)
			memcpy(&out->data[11], values, values_len);
		out->has_result = true;
		out->result = OMCI_RESULT_SUCCESS;
		return 0;
	}

	{
		pon_writer_t w;

		if (OMCI_EXTENDED_HEADER_LEN + 3u + values_len > sizeof(out->data))
			return -EMSGSIZE;
		pon_writer_init(&w, out->data, sizeof(out->data));
		(void)pon_write_be16(&w, req->tci);
		(void)pon_write_u8(&w, (uint8_t)((req->message_type & 0x1fu) | 0x20u));
		(void)pon_write_u8(&w, OMCI_DEVICE_ID_EXTENDED);
		(void)pon_write_be16(&w, req->class_id);
		(void)pon_write_be16(&w, req->entity_id);
		(void)pon_write_be16(&w, (uint16_t)(3u + values_len));
		(void)pon_write_u8(&w, OMCI_RESULT_SUCCESS);
		(void)pon_write_be16(&w, returned_mask);
		if (values_len > 0u)
			(void)pon_write_bytes(&w, values, values_len);
		if (w.overflow)
			return -EMSGSIZE;
		out->len = w.len;
		out->has_result = true;
		out->result = OMCI_RESULT_SUCCESS;
		return 0;
	}
}

int omci_resp_mib_upload(const omci_request_t *req, uint16_t command_count, omci_response_t *out)
{
	if (!req || !out)
		return -EINVAL;

	if (req->encoding == OMCI_ENC_BASELINE) {
		write_baseline_header(req, out);
		out->data[8] = (uint8_t)(command_count >> 8);
		out->data[9] = (uint8_t)(command_count & 0xffu);
		out->has_result = false;
		out->result = 0u;
		return 0;
	}

	{
		uint8_t content[2];

		content[0] = (uint8_t)(command_count >> 8);
		content[1] = (uint8_t)(command_count & 0xffu);
		return write_extended(req, content, sizeof(content), false, 0u, out);
	}
}

int omci_resp_get_all_alarms(const omci_request_t *req, uint16_t count, omci_response_t *out)
{
	return omci_resp_mib_upload(req, count, out);
}

int omci_resp_get_all_alarms_next_empty(const omci_request_t *req, omci_response_t *out)
{
	if (!req || !out)
		return -EINVAL;
	if (req->encoding == OMCI_ENC_BASELINE) {
		write_baseline_header(req, out);
		out->has_result = false;
		out->result = 0u;
		return 0;
	}
	return write_extended(req, NULL, 0u, false, 0u, out);
}

int omci_resp_mib_upload_next(const omci_request_t *req, uint16_t class_id, uint16_t entity_id,
			      uint16_t attribute_mask, const uint8_t *values, size_t values_len,
			      omci_response_t *out)
{
	if (!req || !out)
		return -EINVAL;

	if (req->encoding == OMCI_ENC_BASELINE) {
		if (values_len > OMCI_BASELINE_UPLOAD_CAPACITY)
			return -EMSGSIZE;
		write_baseline_header(req, out);
		out->data[8] = (uint8_t)(class_id >> 8);
		out->data[9] = (uint8_t)(class_id & 0xffu);
		out->data[10] = (uint8_t)(entity_id >> 8);
		out->data[11] = (uint8_t)(entity_id & 0xffu);
		out->data[12] = (uint8_t)(attribute_mask >> 8);
		out->data[13] = (uint8_t)(attribute_mask & 0xffu);
		if (values_len > 0u)
			memcpy(&out->data[14], values, values_len);
		out->has_result = false;
		out->result = 0u;
		return 0;
	}

	if (class_id == 0u && entity_id == 0u && attribute_mask == 0u && values_len == 0u)
		return write_extended(req, NULL, 0u, false, 0u, out);

	{
		uint8_t content[8 + OMCI_EXTENDED_MAX_PDU_LEN];
		pon_writer_t w;

		if (8u + values_len > sizeof(content))
			return -EMSGSIZE;
		pon_writer_init(&w, content, sizeof(content));
		(void)pon_write_be16(&w, (uint16_t)values_len);
		(void)pon_write_be16(&w, class_id);
		(void)pon_write_be16(&w, entity_id);
		(void)pon_write_be16(&w, attribute_mask);
		if (values_len > 0u)
			(void)pon_write_bytes(&w, values, values_len);
		if (w.overflow)
			return -EMSGSIZE;
		return write_extended(req, content, w.len, false, 0u, out);
	}
}

int omci_resp_sync_time_success(const omci_request_t *req, omci_response_t *out)
{
	if (!req || !out)
		return -EINVAL;
	if (req->encoding == OMCI_ENC_BASELINE)
		return omci_resp_result(req, OMCI_RESULT_SUCCESS, out);

	{
		/* Result information zero confirms synchronization to the 15-minute counter boundary. */
		const uint8_t content[2] = { OMCI_RESULT_SUCCESS, 0u };

		return write_extended(req, content, sizeof(content), true, OMCI_RESULT_SUCCESS, out);
	}
}

int omci_resp_avc(uint16_t tci, uint16_t class_id, uint16_t entity_id,
		  uint16_t attribute_mask, const uint8_t *values, size_t values_len,
		  uint8_t out[OMCI_BASELINE_LEN])
{
	pon_writer_t w;

	if (!out || values_len > OMCI_AVC_MAX_VALUE_LEN)
		return -EMSGSIZE;
	memset(out, 0, OMCI_BASELINE_LEN);
	pon_writer_init(&w, out, OMCI_BASELINE_LEN);
	(void)pon_write_be16(&w, tci);
	(void)pon_write_u8(&w, OMCI_ACTION_AVC);
	(void)pon_write_u8(&w, OMCI_DEVICE_ID_BASELINE);
	(void)pon_write_be16(&w, class_id);
	(void)pon_write_be16(&w, entity_id);
	(void)pon_write_be16(&w, attribute_mask);
	if (values_len > 0u)
		(void)pon_write_bytes(&w, values, values_len);
	/* Autonomous baseline messages use the same 0x0028 trailer as responses. */
	out[42] = 0x00u;
	out[43] = 0x28u;
	return 0;
}

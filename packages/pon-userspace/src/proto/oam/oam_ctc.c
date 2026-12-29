/* SPDX-License-Identifier: GPL-2.0-only */
#include "oam_internal.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "pon/buf.h"

#define INFO_TYPE_ORG_SPECIFIC   0xfeu

#define OPCODE_GET_REQUEST       0x01u
#define OPCODE_GET_RESPONSE      0x02u
#define OPCODE_SET_REQUEST       0x03u
#define OPCODE_SET_RESPONSE      0x04u
#define OPCODE_AUTHENTICATION    0x05u

#define AUTH_REQUEST             0x01u
#define AUTH_RESPONSE            0x02u
#define AUTH_SUCCESS             0x03u
#define AUTH_FAILURE             0x04u
#define AUTH_TYPE_LOID_PASSWORD  0x01u
#define AUTH_TYPE_NAK            0x02u

#define OBJECT_BRANCH_V1         0x36u
#define OBJECT_BRANCH_V2         0x37u
#define OBJECT_LEAF_PORT         0x0001u
#define STANDARD_ATTRIBUTE       0x07u
#define STANDARD_ACTION          0x09u
#define EXTENDED_ATTRIBUTE       0xc7u
#define EXTENDED_ACTION          0xc9u

#define LEAF_ONU_SN              0x0001u
#define LEAF_FIRMWARE_VERSION    0x0002u
#define LEAF_CHIPSET_ID          0x0003u
#define LEAF_ONU_CAPABILITIES_1  0x0004u
#define LEAF_ONU_AUTH_INFO       0x0005u
#define LEAF_ONU_CAPABILITIES_2  0x0007u
#define LEAF_ONU_CAPABILITIES_3  0x000cu
#define LEAF_VLAN                0x0021u

#define SET_OK                   0x80u
#define BAD_PARAMETERS           0x86u
#define NO_RESOURCE              0x87u

typedef struct {
	bool valid;
	uint8_t branch;
	uint16_t leaf;
	uint32_t index;
	size_t encoded_len;
} ctc_object_t;

static const uint16_t LEGACY_PROFILE_LEAVES[] = {
	0x0011u, 0x0012u, 0x0013u, 0x0014u, 0x0015u, 0x0016u,
	0x0017u, 0x0018u, 0x0031u, 0x0032u, 0x0033u,
};

static const uint8_t PRIVATE_HUAWEI_OUI[3] = { 0x00u, 0x0fu, 0x3eu };

static bool is_legacy_profile_leaf(uint16_t leaf)
{
	size_t i;

	for (i = 0u; i < sizeof(LEGACY_PROFILE_LEAVES) / sizeof(LEGACY_PROFILE_LEAVES[0]); i++) {
		if (LEGACY_PROFILE_LEAVES[i] == leaf)
			return true;
	}
	return false;
}

static bool is_attr_or_action(uint8_t branch)
{
	return branch == STANDARD_ATTRIBUTE || branch == STANDARD_ACTION ||
	       branch == EXTENDED_ATTRIBUTE || branch == EXTENDED_ACTION;
}

static bool version_supported(const pon_oam_config_t *cfg, uint8_t ver)
{
	size_t i;

	for (i = 0u; i < cfg->ctc_versions_len; i++) {
		if (cfg->ctc_versions[i] == ver)
			return true;
	}
	return false;
}

static void push_event(oam_ctc_outcome_t *outcome, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));

static void push_event(oam_ctc_outcome_t *outcome, const char *fmt, ...)
{
	va_list ap;

	if (!outcome || outcome->event_count >= OAM_MAX_EVENTS)
		return;
	va_start(ap, fmt);
	vsnprintf(outcome->events[outcome->event_count],
		  sizeof(outcome->events[0]), fmt, ap);
	va_end(ap);
	outcome->event_count++;
}

static void format_var_event(oam_ctc_outcome_t *outcome, const char *op,
			     const ctc_object_t *obj, uint8_t branch,
			     uint16_t leaf, size_t val_len, uint8_t result,
			     const uint8_t *val)
{
	char obj_str[40];
	char hex[(OAM_CTC_MAX_VLAN_RAW * 2u) + 1u];

	if (obj && obj->valid) {
		snprintf(obj_str, sizeof(obj_str), "0x%02x:0x%04x:0x%08x",
			 obj->branch, obj->leaf, obj->index);
	} else {
		snprintf(obj_str, sizeof(obj_str), "global");
	}
	hex[0] = '\0';
	if (val && val_len > 0u) {
		size_t n = (val_len > 64u) ? 64u : val_len;

		pon_hex_encode(val, n, hex);
	}
	push_event(outcome,
		   "CTC %s object=%s branch=0x%02x leaf=0x%04x length=%zu result=0x%02x value=%s",
		   op, obj_str, branch, leaf, val_len, result, hex);
}

bool oam_ctc_enabled(const pon_oam_config_t *cfg)
{
	return cfg && strcmp(cfg->operator_mode, "ctc") == 0;
}

void oam_ctc_init(oam_ctc_session_t *ctc)
{
	if (!ctc)
		return;
	memset(ctc, 0, sizeof(*ctc));
	ctc->state = OAM_CTC_PASSIVE_WAIT;
	ctc->authentication = "not-requested";
}

const char *oam_ctc_state_name(oam_ctc_state_t state)
{
	switch (state) {
	case OAM_CTC_OFFERED:      return "version-offered";
	case OAM_CTC_OPERATIONAL:  return "operational";
	case OAM_CTC_PASSIVE_WAIT:
	default:                   return "passive-wait";
	}
}

int oam_ctc_handle_info_tlv(oam_ctc_session_t *ctc,
			    const uint8_t *tlv, size_t tlv_len,
			    const pon_oam_config_t *cfg,
			    uint8_t *out, size_t out_cap, size_t *out_len,
			    const char **err_out)
{
	size_t length;
	pon_writer_t w;

	if (!ctc || !tlv || !cfg || !out) {
		if (err_out)
			*err_out = "invalid CTC TLV argument";
		return -EINVAL;
	}
	if (tlv_len < 7u || tlv[0] != INFO_TYPE_ORG_SPECIFIC) {
		if (err_out)
			*err_out = "CTC information TLV is truncated";
		return -EBADMSG;
	}
	length = tlv[1];
	if (length < 7u || length > tlv_len || ((length - 7u) % 4u) != 0u) {
		if (err_out)
			*err_out = "CTC information TLV has an invalid length";
		return -EBADMSG;
	}

	pon_writer_init(&w, out, out_cap);
	if (length > 7u) {
		size_t i;

		ctc->state = OAM_CTC_OFFERED;
		ctc->has_selected_version = false;
		(void)pon_write_u8(&w, INFO_TYPE_ORG_SPECIFIC);
		(void)pon_write_u8(&w, (uint8_t)(7u + cfg->ctc_versions_len * 4u));
		(void)pon_write_bytes(&w, cfg->ctc_oui, 3u);
		(void)pon_write_u8(&w, 1u);
		(void)pon_write_u8(&w, 0u);
		for (i = 0u; i < cfg->ctc_versions_len; i++) {
			(void)pon_write_bytes(&w, cfg->ctc_oui, 3u);
			(void)pon_write_u8(&w, cfg->ctc_versions[i]);
		}
	} else if (ctc->state == OAM_CTC_OFFERED && tlv[5] == 1u &&
		   version_supported(cfg, tlv[6])) {
		ctc->state = OAM_CTC_OPERATIONAL;
		ctc->has_selected_version = true;
		ctc->selected_version = tlv[6];
		(void)pon_write_u8(&w, INFO_TYPE_ORG_SPECIFIC);
		(void)pon_write_u8(&w, 7u);
		(void)pon_write_bytes(&w, cfg->ctc_oui, 3u);
		(void)pon_write_u8(&w, 1u);
		(void)pon_write_u8(&w, tlv[6]);
	} else if (ctc->state == OAM_CTC_OPERATIONAL && ctc->has_selected_version &&
		   tlv[6] == ctc->selected_version) {
		(void)pon_write_u8(&w, INFO_TYPE_ORG_SPECIFIC);
		(void)pon_write_u8(&w, 7u);
		(void)pon_write_bytes(&w, cfg->ctc_oui, 3u);
		(void)pon_write_u8(&w, 1u);
		(void)pon_write_u8(&w, tlv[6]);
	} else {
		ctc->state = OAM_CTC_PASSIVE_WAIT;
		ctc->has_selected_version = false;
		(void)pon_write_u8(&w, INFO_TYPE_ORG_SPECIFIC);
		(void)pon_write_u8(&w, 7u);
		(void)pon_write_bytes(&w, cfg->ctc_oui, 3u);
		(void)pon_write_u8(&w, 0u);
		(void)pon_write_u8(&w, tlv[6]);
	}

	if (w.overflow) {
		if (err_out)
			*err_out = "CTC information response exceeds buffer";
		return -ENOBUFS;
	}
	if (out_len)
		*out_len = w.len;
	return 0;
}

static int parse_object(const uint8_t *data, size_t len, ctc_object_t *out,
			const char **err_out)
{
	pon_reader_t r;
	uint8_t branch = 0u, width = 0u;
	uint16_t leaf = 0u;

	pon_reader_init(&r, data, len);
	if (!pon_read_u8(&r, &branch) || !pon_read_be16(&r, &leaf) || !pon_read_u8(&r, &width)) {
		if (err_out)
			*err_out = "CTC object TLV is truncated";
		return -EBADMSG;
	}
	if (branch == OBJECT_BRANCH_V1 && width == 1u) {
		uint8_t idx = 0u;

		if (!pon_read_u8(&r, &idx)) {
			if (err_out)
				*err_out = "CTC object TLV is truncated";
			return -EBADMSG;
		}
		out->valid = true;
		out->branch = branch;
		out->leaf = leaf;
		out->index = idx;
		out->encoded_len = r.pos;
		return 0;
	}
	if (branch == OBJECT_BRANCH_V2 && width == 4u) {
		uint32_t idx = 0u;

		if (!pon_read_be32(&r, &idx)) {
			if (err_out)
				*err_out = "CTC object TLV is truncated";
			return -EBADMSG;
		}
		out->valid = true;
		out->branch = branch;
		out->leaf = leaf;
		out->index = idx;
		out->encoded_len = r.pos;
		return 0;
	}
	if (err_out)
		*err_out = "CTC object TLV has an invalid width or length";
	return -EBADMSG;
}

static void encode_object(pon_writer_t *w, const ctc_object_t *obj)
{
	(void)pon_write_u8(w, obj->branch);
	(void)pon_write_be16(w, obj->leaf);
	if (obj->branch == OBJECT_BRANCH_V1) {
		(void)pon_write_u8(w, 1u);
		(void)pon_write_u8(w, (uint8_t)obj->index);
	} else {
		(void)pon_write_u8(w, 4u);
		(void)pon_write_be32(w, obj->index);
	}
}

static void encode_data_tlv(pon_writer_t *w, uint8_t branch, uint16_t leaf,
			    const uint8_t *val, size_t val_len)
{
	size_t off = 0u;

	while (off < val_len) {
		size_t chunk = val_len - off;

		if (chunk > 128u)
			chunk = 128u;
		(void)pon_write_u8(w, branch);
		(void)pon_write_be16(w, leaf);
		(void)pon_write_u8(w, (chunk == 128u) ? 0u : (uint8_t)chunk);
		(void)pon_write_bytes(w, val + off, chunk);
		off += chunk;
	}
}

static void encode_result_tlv(pon_writer_t *w, uint8_t branch, uint16_t leaf, uint8_t result)
{
	(void)pon_write_u8(w, branch);
	(void)pon_write_be16(w, leaf);
	(void)pon_write_u8(w, result);
}

static int get_value(uint8_t branch, uint16_t leaf, const ctc_object_t *obj,
		     const pon_oam_config_t *cfg, const uint8_t source_mac[6],
		     uint8_t *out, size_t out_cap, size_t *out_len, uint8_t *err_code)
{
	bool has_obj = (obj && obj->valid);

	if (branch != EXTENDED_ATTRIBUTE) {
		*err_code = BAD_PARAMETERS;
		return -1;
	}

	switch (leaf) {
	case LEAF_ONU_SN:
		if (has_obj)
			break;
		if (cfg->identity_block_set) {
			if (out_cap < 54u) {
				*err_code = NO_RESOURCE;
				return -1;
			}
			memcpy(out, cfg->identity_block, 54u);
			*out_len = 54u;
			return 0;
		}
		if (!cfg->huawei_compat) {
			if (out_cap < 8u) {
				*err_code = NO_RESOURCE;
				return -1;
			}
			pon_oam_encode_onu_serial(cfg, source_mac, out);
			*out_len = 8u;
			return 0;
		}
		/* 54-byte identity block: SN(8) MAC(6) pad(2) HW(6) pad(3) SW(13) pad(2) region(14). */
		if (out_cap < 54u) {
			*err_code = NO_RESOURCE;
			return -1;
		}
		memset(out, 0, 54u);
		pon_oam_encode_onu_serial(cfg, source_mac, &out[0]);
		memcpy(&out[8], source_mac, 6u);
		pon_fixed_width_left(cfg->hw_version, cfg->hw_version_len, &out[16], 6u);
		pon_fixed_width_left(cfg->sw_version, cfg->sw_version_len, &out[25], 13u);
		pon_fixed_width_left(cfg->region_code, cfg->region_code_len, &out[40], 14u);
		*out_len = 54u;
		return 0;

	case LEAF_FIRMWARE_VERSION:
		if (has_obj)
			break;
		if (cfg->huawei_compat) {
			if (out_cap < 2u) {
				*err_code = NO_RESOURCE;
				return -1;
			}
			out[0] = 0x00u;
			out[1] = 0x01u;
			*out_len = 2u;
			return 0;
		}
		{
			size_t n = (cfg->fw_version_len > 127u) ? 127u : cfg->fw_version_len;

			if (n > out_cap)
				n = out_cap;
			if (n > 0u)
				memcpy(out, cfg->fw_version, n);
			*out_len = n;
			return 0;
		}

	case LEAF_CHIPSET_ID:
		if (has_obj || out_cap < 8u)
			break;
		memcpy(out, cfg->chipset_id, 8u);
		*out_len = 8u;
		return 0;

	case LEAF_ONU_AUTH_INFO:
		if (!has_obj && cfg->huawei_compat && out_cap >= 10u) {
			memcpy(out, cfg->auth_info, 10u);
			*out_len = 10u;
			return 0;
		}
		*err_code = NO_RESOURCE;
		return -1;

	case LEAF_ONU_CAPABILITIES_1:
		if (has_obj || out_cap < 26u)
			break;
		memset(out, 0, 26u);
		out[0] = 0x01u;
		out[1] = cfg->ge_ports;
		{
			uint8_t port;
			uint8_t lim = (cfg->ge_ports > 64u) ? 64u : cfg->ge_ports;

			for (port = 0u; port < lim; port++)
				out[2u + 7u - (port / 8u)] |= (uint8_t)(1u << (port % 8u));
		}
		out[21] = 8u;
		out[22] = 8u;
		out[23] = 8u;
		out[24] = 8u;
		*out_len = 26u;
		return 0;

	case LEAF_ONU_CAPABILITIES_2:
		if (has_obj || out_cap < 15u)
			break;
		memset(out, 0, 15u);
		out[3] = 1u;
		out[6] = 1u;
		out[8] = 1u;
		out[14] = cfg->ge_ports;
		*out_len = 15u;
		return 0;

	case LEAF_ONU_CAPABILITIES_3:
		if (has_obj || out_cap < 3u)
			break;
		out[0] = 0u;
		out[1] = 0u;
		out[2] = 1u;
		*out_len = 3u;
		return 0;

	case LEAF_VLAN:
		if (!has_obj || obj->leaf != OBJECT_LEAF_PORT || out_cap < 1u)
			break;
		out[0] = 0u;
		*out_len = 1u;
		return 0;

	default:
		break;
	}

	*err_code = (leaf == LEAF_ONU_AUTH_INFO) ? NO_RESOURCE : BAD_PARAMETERS;
	return -1;
}

static uint8_t set_value(oam_ctc_session_t *ctc, uint8_t branch, uint16_t leaf,
			 const ctc_object_t *obj, const uint8_t *val, size_t val_len,
			 const pon_oam_config_t *cfg)
{
	size_t i;
	size_t pos = ctc->vlan_count;
	bool found = false;
	uint8_t mode;

	if (branch != EXTENDED_ATTRIBUTE) {
		ctc->unsupported_requests++;
		return BAD_PARAMETERS;
	}
	if (!obj || !obj->valid || obj->leaf != OBJECT_LEAF_PORT) {
		ctc->unsupported_requests++;
		return BAD_PARAMETERS;
	}
	if (cfg->huawei_compat && is_legacy_profile_leaf(leaf))
		return SET_OK;
	if (leaf != LEAF_VLAN) {
		ctc->unsupported_requests++;
		return BAD_PARAMETERS;
	}
	if (val_len < 1u || val[0] > 4u)
		return BAD_PARAMETERS;
	mode = val[0];

	for (i = 0u; i < ctc->vlan_count; i++) {
		if (ctc->vlans[i].object_index == obj->index) {
			pos = i;
			found = true;
			break;
		}
		if (ctc->vlans[i].object_index > obj->index) {
			pos = i;
			break;
		}
	}
	if (!found) {
		if (ctc->vlan_count >= OAM_CTC_MAX_VLAN_OBJECTS)
			return NO_RESOURCE;
		if (pos < ctc->vlan_count) {
			memmove(&ctc->vlans[pos + 1u], &ctc->vlans[pos],
				(ctc->vlan_count - pos) * sizeof(ctc->vlans[0]));
		}
		ctc->vlan_count++;
	}
	ctc->vlans[pos].in_use = true;
	ctc->vlans[pos].object_index = obj->index;
	ctc->vlans[pos].mode = mode;
	{
		size_t copy_len = (val_len > OAM_CTC_MAX_VLAN_RAW) ? OAM_CTC_MAX_VLAN_RAW : val_len;

		memcpy(ctc->vlans[pos].raw, val, copy_len);
		ctc->vlans[pos].raw_len = copy_len;
	}
	ctc->has_vlan_last = true;
	ctc->vlan_last = obj->index;
	return SET_OK;
}

static int handle_auth(oam_ctc_session_t *ctc, const uint8_t *data, size_t data_len,
		       const pon_oam_config_t *cfg, oam_ctc_outcome_t *outcome,
		       const char **err_out)
{
	uint8_t code;
	uint16_t length;

	if (data_len < 3u) {
		if (err_out)
			*err_out = "CTC authentication message is truncated";
		return -EBADMSG;
	}
	code = data[0];
	length = (uint16_t)(((uint16_t)data[1] << 8) | (uint16_t)data[2]);

	if (code == AUTH_REQUEST && (length == 1u || length == 0x0101u)) {
		uint8_t auth_type;
		pon_writer_t w;

		if (length == 0x0101u) {
			auth_type = AUTH_TYPE_LOID_PASSWORD;
		} else {
			if (data_len < 4u) {
				if (err_out)
					*err_out = "CTC authentication type is missing";
				return -EBADMSG;
			}
			auth_type = data[3];
		}
		ctc->authentication = "pending";
		ctc->has_auth_failure = false;

		pon_writer_init(&w, outcome->response, sizeof(outcome->response));
		(void)pon_write_bytes(&w, cfg->ctc_oui, 3u);
		(void)pon_write_u8(&w, OPCODE_AUTHENTICATION);
		(void)pon_write_u8(&w, AUTH_RESPONSE);
		if (auth_type == AUTH_TYPE_LOID_PASSWORD) {
			uint8_t loid_buf[24];
			uint8_t pw_buf[12];

			(void)pon_write_be16(&w, 0x0025u);
			(void)pon_write_u8(&w, AUTH_TYPE_LOID_PASSWORD);
			/* CTC stores the LOID right-aligned in a 24-byte field. */
			pon_fixed_width_right(cfg->loid, cfg->loid_len, loid_buf, 24u);
			pon_fixed_width_left(cfg->loid_password, cfg->loid_password_len, pw_buf, 12u);
			(void)pon_write_bytes(&w, loid_buf, 24u);
			(void)pon_write_bytes(&w, pw_buf, 12u);
		} else {
			(void)pon_write_be16(&w, 2u);
			(void)pon_write_u8(&w, AUTH_TYPE_NAK);
			(void)pon_write_u8(&w, AUTH_TYPE_LOID_PASSWORD);
		}
		if (w.overflow)
			return -ENOBUFS;
		outcome->has_response = true;
		outcome->response_len = w.len;
		push_event(outcome, "CTC authentication request type=%u", auth_type);
		return 0;
	}

	if (code == AUTH_SUCCESS) {
		ctc->authentication = "accepted";
		ctc->has_auth_failure = false;
		push_event(outcome, "CTC authentication accepted");
		return 0;
	}

	if (code == AUTH_FAILURE) {
		ctc->authentication = "rejected";
		if (data_len >= 4u) {
			ctc->has_auth_failure = true;
			ctc->auth_failure = data[3];
			push_event(outcome, "CTC authentication rejected reason=0x%02x",
				   data[3]);
		} else {
			ctc->has_auth_failure = false;
			push_event(outcome, "CTC authentication rejected reason=missing");
		}
		return 0;
	}

	if (err_out)
		*err_out = "CTC authentication message has an invalid code or length";
	return -EBADMSG;
}

static int handle_get(oam_ctc_session_t *ctc, const uint8_t *data, size_t data_len,
		      const pon_oam_config_t *cfg, const uint8_t source_mac[6],
		      oam_ctc_outcome_t *outcome, const char **err_out)
{
	size_t offset = 0u;
	ctc_object_t obj;
	bool obj_written = false;
	pon_writer_t w;

	(void)ctc;
	memset(&obj, 0, sizeof(obj));
	pon_writer_init(&w, outcome->response, sizeof(outcome->response));
	(void)pon_write_bytes(&w, cfg->ctc_oui, 3u);
	(void)pon_write_u8(&w, OPCODE_GET_RESPONSE);

	while (offset < data_len) {
		uint8_t branch = data[offset];
		uint16_t leaf;
		uint8_t val[128];
		size_t val_len = 0u;
		uint8_t code = BAD_PARAMETERS;

		if (branch == 0u)
			break;
		if (branch == OBJECT_BRANCH_V1 || branch == OBJECT_BRANCH_V2) {
			if (parse_object(data + offset, data_len - offset, &obj, err_out) != 0)
				return -EBADMSG;
			offset += obj.encoded_len;
			obj_written = false;
			continue;
		}
		if (!is_attr_or_action(branch) || offset + 3u > data_len) {
			if (err_out)
				*err_out = "CTC GET request contains an invalid branch";
			return -EBADMSG;
		}
		leaf = (uint16_t)(((uint16_t)data[offset + 1u] << 8) | data[offset + 2u]);
		if (obj.valid && !obj_written) {
			encode_object(&w, &obj);
			obj_written = true;
		}
		if (get_value(branch, leaf, &obj, cfg, source_mac,
			      val, sizeof(val), &val_len, &code) == 0) {
			format_var_event(outcome, "GET", &obj, branch, leaf, val_len, SET_OK, NULL);
			encode_data_tlv(&w, branch, leaf, val, val_len);
		} else {
			format_var_event(outcome, "GET", &obj, branch, leaf, 0u, code, NULL);
			encode_result_tlv(&w, branch, leaf, code);
		}
		offset += 3u;
	}
	(void)pon_write_u8(&w, 0u);
	if (w.overflow)
		return -ENOBUFS;
	outcome->has_response = true;
	outcome->response_len = w.len;
	return 0;
}

static int handle_set(oam_ctc_session_t *ctc, const uint8_t *data, size_t data_len,
		      const pon_oam_config_t *cfg, oam_ctc_outcome_t *outcome,
		      const char **err_out)
{
	size_t offset = 0u;
	ctc_object_t obj;
	bool obj_written = false;
	pon_writer_t w;

	memset(&obj, 0, sizeof(obj));
	pon_writer_init(&w, outcome->response, sizeof(outcome->response));
	(void)pon_write_bytes(&w, cfg->ctc_oui, 3u);
	(void)pon_write_u8(&w, OPCODE_SET_RESPONSE);

	while (offset < data_len) {
		uint8_t branch = data[offset];
		uint16_t leaf;
		const uint8_t *val;
		size_t val_len;
		size_t consumed;
		uint8_t result;

		if (branch == 0u)
			break;
		if (branch == OBJECT_BRANCH_V1 || branch == OBJECT_BRANCH_V2) {
			if (parse_object(data + offset, data_len - offset, &obj, err_out) != 0)
				return -EBADMSG;
			offset += obj.encoded_len;
			obj_written = false;
			continue;
		}
		if (!is_attr_or_action(branch) || offset + 3u > data_len) {
			if (err_out)
				*err_out = "CTC SET request contains an invalid branch";
			return -EBADMSG;
		}
		leaf = (uint16_t)(((uint16_t)data[offset + 1u] << 8) | data[offset + 2u]);
		if (branch == EXTENDED_ACTION && leaf == 0x0001u) {
			val = NULL;
			val_len = 0u;
			consumed = 3u;
		} else {
			size_t width;

			if (offset + 4u > data_len) {
				if (err_out)
					*err_out = "CTC SET value length is missing";
				return -EBADMSG;
			}
			width = (data[offset + 3u] == 0u) ? 128u : (size_t)data[offset + 3u];
			if (offset + 4u + width > data_len) {
				if (err_out)
					*err_out = "CTC SET value is truncated";
				return -EBADMSG;
			}
			val = data + offset + 4u;
			val_len = width;
			consumed = 4u + width;
		}
		result = set_value(ctc, branch, leaf, &obj, val, val_len, cfg);
		format_var_event(outcome, "SET", &obj, branch, leaf, val_len, result, val);
		if (obj.valid && !obj_written) {
			encode_object(&w, &obj);
			obj_written = true;
		}
		encode_result_tlv(&w, branch, leaf, result);
		offset += consumed;
	}
	(void)pon_write_u8(&w, 0u);
	if (w.overflow)
		return -ENOBUFS;
	outcome->has_response = true;
	outcome->response_len = w.len;
	return 0;
}

int oam_ctc_handle_org_pdu(oam_ctc_session_t *ctc,
			   const uint8_t *payload, size_t payload_len,
			   const pon_oam_config_t *cfg,
			   const uint8_t source_mac[6],
			   oam_ctc_outcome_t *outcome,
			   const char **err_out)
{
	if (!ctc || !payload || !cfg || !source_mac || !outcome) {
		if (err_out)
			*err_out = "invalid CTC org PDU argument";
		return -EINVAL;
	}
	memset(outcome, 0, sizeof(*outcome));
	if (payload_len < 4u) {
		if (err_out)
			*err_out = "CTC organization PDU is truncated";
		return -EBADMSG;
	}

	if (memcmp(payload, cfg->ctc_oui, 3u) != 0) {
		uint8_t ext;
		uint8_t resp_ext;

		if (!cfg->huawei_compat || memcmp(payload, PRIVATE_HUAWEI_OUI, 3u) != 0) {
			if (err_out)
				*err_out = "CTC organization PDU has an unexpected OUI";
			return -EBADMSG;
		}
		ext = payload[3];
		if (ext == 0x01u)
			resp_ext = 0x02u;
		else if (ext == 0x03u)
			resp_ext = 0x04u;
		else {
			ctc->unsupported_requests++;
			push_event(outcome, "private OUI ext=0x%02x ignored", ext);
			return 0;
		}
		memcpy(outcome->response, payload, 3u);
		outcome->response[3] = resp_ext;
		outcome->response_len = 4u;
		if (payload_len >= 7u) {
			memcpy(&outcome->response[4], &payload[4], 3u);
			outcome->response_len = 7u;
		}
		outcome->has_response = true;
		push_event(outcome, "private OUI ext=0x%02x answered 0x%02x", ext, resp_ext);
		return 0;
	}

	if (ctc->state != OAM_CTC_OPERATIONAL) {
		if (err_out)
			*err_out = "CTC organization PDU arrived before version negotiation";
		return -EBADMSG;
	}

	switch (payload[3]) {
	case OPCODE_AUTHENTICATION:
		return handle_auth(ctc, payload + 4u, payload_len - 4u, cfg, outcome, err_out);
	case OPCODE_GET_REQUEST:
		ctc->get_requests++;
		return handle_get(ctc, payload + 4u, payload_len - 4u, cfg, source_mac,
				  outcome, err_out);
	case OPCODE_SET_REQUEST:
		ctc->set_requests++;
		return handle_set(ctc, payload + 4u, payload_len - 4u, cfg, outcome, err_out);
	default:
		ctc->unsupported_requests++;
		push_event(outcome, "CTC opcode=0x%02x result=unsupported", payload[3]);
		return 0;
	}
}

static void insert_u16_sorted(uint16_t *arr, size_t *count, size_t cap, uint16_t v)
{
	size_t i, pos = *count;

	for (i = 0u; i < *count; i++) {
		if (arr[i] == v)
			return;
		if (arr[i] > v) {
			pos = i;
			break;
		}
	}
	if (*count >= cap)
		return;
	if (pos < *count)
		memmove(&arr[pos + 1u], &arr[pos], (*count - pos) * sizeof(arr[0]));
	arr[pos] = v;
	(*count)++;
}

void oam_ctc_collect_vlan_ids(const oam_ctc_session_t *ctc,
			      bool *has_last_obj, uint32_t *last_obj,
			      bool *has_last_mode, uint8_t *last_mode,
			      uint16_t *ids, size_t *id_count, size_t id_cap)
{
	size_t i;

	if (has_last_obj)
		*has_last_obj = false;
	if (has_last_mode)
		*has_last_mode = false;
	if (id_count)
		*id_count = 0u;
	if (!ctc)
		return;

	for (i = 0u; i < ctc->vlan_count; i++) {
		const oam_ctc_vlan_t *v = &ctc->vlans[i];

		if (ctc->has_vlan_last && v->object_index == ctc->vlan_last) {
			if (has_last_obj && last_obj) {
				*has_last_obj = true;
				*last_obj = v->object_index;
			}
			if (has_last_mode && last_mode) {
				*has_last_mode = true;
				*last_mode = v->mode;
			}
		}
		if (v->mode == 0u || v->raw_len < 5u || !ids || !id_count)
			continue;
		{
			size_t off;

			for (off = 1u; off + 4u <= v->raw_len; off += 4u) {
				uint32_t tag = ((uint32_t)v->raw[off] << 24) |
					       ((uint32_t)v->raw[off + 1u] << 16) |
					       ((uint32_t)v->raw[off + 2u] << 8) |
					       (uint32_t)v->raw[off + 3u];
				insert_u16_sorted(ids, id_count, id_cap, (uint16_t)(tag & 0x0fffu));
			}
		}
	}
}

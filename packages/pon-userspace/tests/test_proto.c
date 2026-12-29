/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "pon/buf.h"
#include "pon/config.h"
#include "pon/crypto_cmac.h"
#include "pon/datapath.h"
#include "pon/hal.h"
#include "pon/proto.h"

#include "../src/proto/omci/omci_internal.h"
#include "../src/proto/oam/oam_internal.h"

struct pon_hal_ctx {
	bool has_active_serial;
	uint8_t active_serial[8];
	bool dp_configured;
	pon_datapath_spec_t dp;
	int apply_rc;
	int apply_calls;
	int clear_calls;
	bool msk_installed;
	int msk_install_rc;
	uint8_t msk[16];
	bool service_ready;
	int service_ready_calls;
};

static int stub_read_hw_identity(pon_hal_ctx_t *ctx, pon_hw_identity_t *out)
{
	memset(out, 0, sizeof(*out));
	if (ctx->has_active_serial) {
		out->has_active_serial = true;
		memcpy(out->active_serial, ctx->active_serial, 8u);
	}
	return 0;
}

static int stub_read_datapath(pon_hal_ctx_t *ctx, pon_datapath_spec_t *out,
			      bool *configured, uint32_t *pending_count)
{
	*out = ctx->dp;
	*configured = ctx->dp_configured;
	*pending_count = 0u;
	return 0;
}

static int stub_apply_datapath(pon_hal_ctx_t *ctx, const pon_datapath_spec_t *spec)
{
	ctx->apply_calls++;
	if (ctx->apply_rc != 0)
		return ctx->apply_rc;
	ctx->dp = *spec;
	ctx->dp_configured = true;
	return 0;
}

static int stub_clear_datapath(pon_hal_ctx_t *ctx)
{
	ctx->clear_calls++;
	ctx->dp.count = 0u;
	ctx->dp_configured = false;
	return 0;
}

static int stub_install_msk(pon_hal_ctx_t *ctx, const uint8_t msk[16])
{
	if (ctx->msk_install_rc != 0)
		return ctx->msk_install_rc;
	ctx->msk_installed = true;
	memcpy(ctx->msk, msk, 16u);
	return 0;
}

static int stub_set_service_ready(pon_hal_ctx_t *ctx, bool ready)
{
	ctx->service_ready = ready;
	ctx->service_ready_calls++;
	return 0;
}

static const pon_hal_ops_t STUB_HAL = {
	.name = "stub",
	.read_hw_identity = stub_read_hw_identity,
	.read_datapath = stub_read_datapath,
	.apply_datapath = stub_apply_datapath,
	.clear_datapath = stub_clear_datapath,
	.install_omci_msk = stub_install_msk,
	.set_service_ready = stub_set_service_ready,
};

static void put_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)(v & 0xffu);
}

static uint16_t get_be16(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t get_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | p[3];
}

static pon_omci_config_t make_omci_cfg(void)
{
	pon_omci_config_t cfg;

	memset(&cfg, 0, sizeof(cfg));
	cfg.omcc_version = 0xb0u;
	cfg.alloc_id_timeout = 30u;
	memcpy(cfg.vendor_id, "TEST", 4u);
	cfg.vendor_id_len = 4u;
	memcpy(cfg.equipment_id, "TEST-ONU-1", 10u);
	cfg.equipment_id_len = 10u;
	memcpy(cfg.hw_version, "HW1", 3u);
	cfg.hw_version_len = 3u;
	memcpy(cfg.sw_version, "SW1", 3u);
	cfg.sw_version_len = 3u;
	memcpy(cfg.operator_id, "CTC", 3u);
	cfg.operator_id_len = 3u;
	memcpy(cfg.loid, "LOID1234", 8u);
	cfg.loid_len = 8u;
	memcpy(cfg.loid_password, "PW5678", 6u);
	cfg.loid_password_len = 6u;
	memcpy(cfg.serial_number, "TEST12345678", 12u);
	cfg.serial_number_len = 12u;
	return cfg;
}

static size_t build_omci_baseline(uint8_t out[44], uint16_t tci, uint8_t action,
				  uint16_t class_id, uint16_t entity_id,
				  uint16_t mask, const uint8_t *content, size_t len)
{
	memset(out, 0, 44u);
	put_be16(&out[0], tci);
	out[2] = (uint8_t)(action | 0x40u);
	out[3] = OMCI_DEVICE_ID_BASELINE;
	put_be16(&out[4], class_id);
	put_be16(&out[6], entity_id);
	if (action == OMCI_ACTION_CREATE) {
		assert(len <= 32u);
		if (content && len > 0u)
			memcpy(&out[8], content, len);
	} else {
		put_be16(&out[8], mask);
		assert(len <= 30u);
		if (content && len > 0u)
			memcpy(&out[10], content, len);
	}
	out[42] = 0x00u;
	out[43] = 0x28u;
	return 44u;
}

static size_t build_omci_extended(uint8_t *out, uint16_t tci, uint8_t action,
				  uint16_t class_id, uint16_t entity_id,
				  uint16_t mask, const uint8_t *content, size_t len)
{
	put_be16(&out[0], tci);
	out[2] = (uint8_t)(action | 0x40u);
	out[3] = OMCI_DEVICE_ID_EXTENDED;
	put_be16(&out[4], class_id);
	put_be16(&out[6], entity_id);
	if (action == OMCI_ACTION_CREATE) {
		put_be16(&out[8], (uint16_t)len);
		if (content && len > 0u)
			memcpy(&out[10], content, len);
		return 10u + len;
	}
	put_be16(&out[8], (uint16_t)(2u + len));
	put_be16(&out[10], mask);
	if (content && len > 0u)
		memcpy(&out[12], content, len);
	return 12u + len;
}

static uint8_t send_omci(pon_omci_agent_t *agent, const uint8_t *rx, size_t rx_len,
			 uint8_t *tx, size_t tx_cap, size_t *tx_len,
			 uint8_t *avc, size_t avc_cap, size_t *avc_len)
{
	int rc = pon_omci_agent_handle_frame(agent, rx, rx_len, tx, tx_cap, tx_len,
					     avc, avc_cap, avc_len);
	assert(rc == 0);
	assert(*tx_len > 0u);
	return (tx[3] == OMCI_DEVICE_ID_BASELINE) ? tx[8] : tx[10];
}

static void test_omci_schema_invariants(void)
{
	size_t count = 0u;
	const omci_me_def_t *tbl = omci_schema_table(&count);
	size_t i;

	assert(count == 47u);
	for (i = 0u; i < count; i++) {
		uint8_t prev = 0u;
		size_t a;

		if (i > 0u)
			assert(tbl[i - 1u].class_id < tbl[i].class_id);
		assert(omci_schema_find(tbl[i].class_id) == &tbl[i]);
		for (a = 0u; a < tbl[i].attr_count; a++) {
			const omci_attr_def_t *ad = &tbl[i].attrs[a];

			assert(ad->index >= 1u && ad->index <= 16u);
			assert(ad->index > prev);
			prev = ad->index;
			assert(ad->length > 0u);
			if (ad->kind == OMCI_ATTR_SCALAR) {
				assert(ad->length <= OMCI_MAX_SCALAR_LEN);
				assert(ad->default_len == 0u || ad->default_len == ad->length);
			} else {
				assert(ad->length <= OMCI_MAX_TABLE_ROW_LEN);
				assert(ad->default_len == 0u);
			}
		}
	}
	assert(omci_schema_find(0x1234u) == NULL);
}

static void test_omci_framing_and_cache(void)
{
	pon_omci_config_t cfg = make_omci_cfg();
	pon_hal_ctx_t ctx;
	pon_omci_agent_t *agent;
	uint8_t rx[2048], tx[2048], avc[512];
	size_t rx_len, tx_len = 0u, avc_len = 0u;
	char ipc[8192];

	memset(&ctx, 0, sizeof(ctx));
	agent = pon_omci_agent_create("omci0", &cfg, &STUB_HAL, &ctx);
	assert(agent != NULL);

	/* Baseline GET ONU-G vendor/hw/serial (mask 0xe000) */
	rx_len = build_omci_baseline(rx, 0x1234u, OMCI_ACTION_GET,
				     OMCI_CLASS_ONU_G, 0u, 0xe000u, NULL, 0u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	assert(tx_len == 44u);
	assert(tx[0] == 0x12u && tx[1] == 0x34u);
	assert(tx[2] == (OMCI_ACTION_GET | 0x20u));
	assert(tx[42] == 0x00u && tx[43] == 0x28u);
	assert(memcmp(&tx[11], "TEST", 4u) == 0);
	assert(memcmp(&tx[15], "HW1\0", 4u) == 0);
	assert(memcmp(&tx[29], "TEST\x12\x34\x56\x78", 8u) == 0);

	/* Baseline with 4-byte trailing MIC (48 bytes) */
	memcpy(&rx[44], "\xde\xad\xbe\xef", 4u);
	assert(send_omci(agent, rx, 48u, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	assert(tx_len == 44u);

	/* Retransmission cache hit on exact frame */
	assert(send_omci(agent, rx, 44u, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	assert(pon_omci_agent_ipc_handle(agent, "EVENTS 1 0", ipc, sizeof(ipc)) == 0);
	assert(strstr(ipc, "retransmission=true") != NULL);

	/* Clear cache on line down */
	pon_omci_agent_on_line_down(agent);
	assert(send_omci(agent, rx, 44u, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);

	/* Extended GET ONU2-G (equipment_id + omcc_version) */
	rx_len = build_omci_extended(rx, 0x2345u, OMCI_ACTION_GET,
				     OMCI_CLASS_ONU2_G, 0u, 0xc000u, NULL, 0u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	assert(tx[3] == OMCI_DEVICE_ID_EXTENDED);
	assert(get_be16(&tx[8]) == tx_len - 10u);
	assert(get_be16(&tx[11]) == 0xc000u);
	assert(memcmp(&tx[17], "TEST-ONU-1", 10u) == 0);
	assert(tx[37] == 0xb0u);

	/* SynchronizeTime (baseline & extended) */
	rx_len = build_omci_baseline(rx, 0x33u, OMCI_ACTION_SYNCHRONIZE_TIME,
				     OMCI_CLASS_ONU_G, 0u, 0u, NULL, 0u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	rx_len = build_omci_extended(rx, 0x34u, OMCI_ACTION_SYNCHRONIZE_TIME,
				     OMCI_CLASS_ONU_G, 0u, 0u, NULL, 0u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	assert(get_be16(&tx[8]) == 2u && tx[11] == 0u);

	/* GetAllAlarms / GetAllAlarmsNext */
	rx_len = build_omci_baseline(rx, 0x35u, OMCI_ACTION_GET_ALL_ALARMS,
				     OMCI_CLASS_ONU_DATA, 0u, 0u, NULL, 0u);
	assert(pon_omci_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
					   avc, sizeof(avc), &avc_len) == 0);
	assert(get_be16(&tx[8]) == 0u);
	rx_len = build_omci_baseline(rx, 0x36u, OMCI_ACTION_GET_ALL_ALARMS_NEXT,
				     OMCI_CLASS_ONU_DATA, 0u, 0u, NULL, 0u);
	assert(pon_omci_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
					   avc, sizeof(avc), &avc_len) == 0);
	assert(tx_len == 44u);

	pon_omci_agent_destroy(agent);
}

static void test_omci_crud_upload_reset_and_loid(void)
{
	pon_omci_config_t cfg = make_omci_cfg();
	pon_hal_ctx_t ctx;
	pon_omci_agent_t *agent;
	uint8_t rx[2048], tx[2048], avc[512];
	size_t rx_len, tx_len = 0u, avc_len = 0u;
	uint8_t pm_payload[2] = { 0x12u, 0x34u };
	uint8_t pm_payload2[2] = { 0x56u, 0x78u };
	uint8_t ext_vlan_create[3] = { 0x02u, 0x01u, 0x01u };
	uint8_t row16[16];
	uint16_t upload_cnt, seq;
	bool saw_loid = false;
	char status[8192];

	memset(&ctx, 0, sizeof(ctx));
	cfg.alcl_hgu = true;
	agent = pon_omci_agent_create("omci0", &cfg, &STUB_HAL, &ctx);
	assert(agent != NULL);

	/* ALCL HGU IDs */
	rx_len = build_omci_baseline(rx, 1u, OMCI_ACTION_GET,
				     OMCI_CLASS_ANI_G, 0x8001u, 0xc000u, NULL, 0u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	assert(tx[11] == 1u && get_be16(&tx[12]) == 16u);

	/* Create PM entity, duplicate idempotent, conflicting INSTANCE_EXISTS */
	rx_len = build_omci_baseline(rx, 2u, OMCI_ACTION_CREATE,
				     OMCI_CLASS_ETHERNET_PM_HISTORY_DATA, 1u, 0u,
				     pm_payload, sizeof(pm_payload));
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	rx_len = build_omci_baseline(rx, 3u, OMCI_ACTION_CREATE,
				     OMCI_CLASS_ETHERNET_PM_HISTORY_DATA, 1u, 0u,
				     pm_payload2, sizeof(pm_payload2));
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_INSTANCE_EXISTS);

	/* GetCurrentData & Delete */
	rx_len = build_omci_baseline(rx, 4u, OMCI_ACTION_GET_CURRENT_DATA,
				     OMCI_CLASS_ETHERNET_PM_HISTORY_DATA, 1u, 0x4000u, NULL, 0u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	assert(tx[11] == 0x12u && tx[12] == 0x34u);

	/* Vendor 351 create/get/delete, omitted from OMCI class capability table */
	rx_len = build_omci_baseline(rx, 5u, OMCI_ACTION_CREATE,
				     OMCI_CLASS_VENDOR_351, 2u, 0u,
				     pm_payload, sizeof(pm_payload));
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	rx_len = build_omci_baseline(rx, 6u, OMCI_ACTION_DELETE,
				     OMCI_CLASS_VENDOR_351, 2u, 0u, NULL, 0u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);

	/* Class 47 auto-creates Class 79 */
	{
		uint8_t bp[14];

		memset(bp, 0, sizeof(bp));
		rx_len = build_omci_extended(rx, 7u, OMCI_ACTION_CREATE,
					     OMCI_CLASS_MAC_BRIDGE_PORT_CONFIG_DATA, 5u, 0u,
					     bp, sizeof(bp));
		assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
				 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
		{
			uint8_t one = 1u;

			rx_len = build_omci_baseline(rx, 8u, OMCI_ACTION_SET,
						     OMCI_CLASS_MAC_BRIDGE_PORT_FILTER_PREASSIGN,
						     5u, 0x8000u, &one, 1u);
			assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
					 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
		}
		rx_len = build_omci_baseline(rx, 9u, OMCI_ACTION_DELETE,
					     OMCI_CLASS_MAC_BRIDGE_PORT_CONFIG_DATA, 5u, 0u,
					     NULL, 0u);
		assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
				 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
		rx_len = build_omci_baseline(rx, 10u, OMCI_ACTION_GET,
					     OMCI_CLASS_MAC_BRIDGE_PORT_FILTER_PREASSIGN,
					     5u, 0x8000u, NULL, 0u);
		assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
				 avc, sizeof(avc), &avc_len) == OMCI_RESULT_UNKNOWN_INSTANCE);
	}

	/* SetTable / GetNext / overflow > 256 rows */
	rx_len = build_omci_baseline(rx, 11u, OMCI_ACTION_CREATE,
				     OMCI_CLASS_EXTENDED_VLAN_TAGGING, 1u, 0u,
				     ext_vlan_create, sizeof(ext_vlan_create));
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);

	for (uint32_t r = 0u; r < OMCI_MAX_TABLE_ROWS; r++) {
		memset(row16, 0, sizeof(row16));
		put_be16(&row16[0], (uint16_t)(r + 1u));
		row16[11] = 0x10u;
		rx_len = build_omci_extended(rx, (uint16_t)(100u + r), OMCI_ACTION_SET_TABLE,
					     OMCI_CLASS_EXTENDED_VLAN_TAGGING, 1u, 0x0400u,
					     row16, sizeof(row16));
		assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
				 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	}
	/* Row 257 must return PARAMETER_ERROR */
	memset(row16, 0, sizeof(row16));
	put_be16(&row16[0], 999u);
	rx_len = build_omci_extended(rx, 900u, OMCI_ACTION_SET_TABLE,
				     OMCI_CLASS_EXTENDED_VLAN_TAGGING, 1u, 0x0400u,
				     row16, sizeof(row16));
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_PARAMETER_ERROR);

	/* Delete row 1 with all-0xff tail */
	memset(row16, 0, sizeof(row16));
	put_be16(&row16[0], 1u);
	memset(&row16[8], 0xff, 8u);
	rx_len = build_omci_extended(rx, 901u, OMCI_ACTION_SET_TABLE,
				     OMCI_CLASS_EXTENDED_VLAN_TAGGING, 1u, 0x0400u,
				     row16, sizeof(row16));
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);

	/* Get OMCI capability class table & verify Vendor 351 is absent */
	rx_len = build_omci_extended(rx, 902u, OMCI_ACTION_GET,
				     OMCI_CLASS_OMCI, 0u, 0x8000u, NULL, 0u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	{
		uint32_t tbl_len = get_be32(&tx[17]);
		uint8_t seq_b[2] = { 0u, 0u };
		bool saw_351 = false, saw_ext_pm = false;

		assert(tbl_len > 0u);
		rx_len = build_omci_extended(rx, 903u, OMCI_ACTION_GET_NEXT,
					     OMCI_CLASS_OMCI, 0u, 0x8000u, seq_b, 2u);
		assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
				 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
		for (size_t off = 13u; off + 2u <= tx_len; off += 2u) {
			uint16_t cid = get_be16(&tx[off]);

			if (cid == OMCI_CLASS_VENDOR_351)
				saw_351 = true;
			if (cid == OMCI_CLASS_ETHERNET_FRAME_EXTENDED_PM)
				saw_ext_pm = true;
		}
		assert(!saw_351);
		assert(saw_ext_pm);
	}

	/* CTC LOID Authentication (0xfffa): SET attr 4 = 1 -> accepted */
	{
		uint8_t accepted = 1u;

		rx_len = build_omci_baseline(rx, 910u, OMCI_ACTION_SET,
					     OMCI_CLASS_CTC_LOID_AUTH, 0u, 0x1000u,
					     &accepted, 1u);
		assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
				 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
		assert(pon_omci_agent_ipc_handle(agent, "STATUS 1", status, sizeof(status)) == 0);
		assert(strstr(status, "\"authentication_status\":1") != NULL);
		assert(strstr(status, "\"authentication_meaning\":\"accepted\"") != NULL);
	}

	/* MIB Upload full walk: 0xfffa must be omitted */
	rx_len = build_omci_baseline(rx, 911u, OMCI_ACTION_MIB_UPLOAD,
				     OMCI_CLASS_ONU_DATA, 0u, 0u, NULL, 0u);
	assert(pon_omci_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
					   avc, sizeof(avc), &avc_len) == 0);
	upload_cnt = get_be16(&tx[8]);
	assert(upload_cnt > 100u);
	for (seq = 0u; seq < upload_cnt; seq++) {
		rx_len = build_omci_baseline(rx, (uint16_t)(1000u + seq),
					     OMCI_ACTION_MIB_UPLOAD_NEXT,
					     OMCI_CLASS_ONU_DATA, 0u, seq, NULL, 0u);
		assert(pon_omci_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
						   avc, sizeof(avc), &avc_len) == 0);
		if (get_be16(&tx[8]) == OMCI_CLASS_CTC_LOID_AUTH)
			saw_loid = true;
	}
	assert(!saw_loid);
	/* Past-end upload next returns zeroes */
	rx_len = build_omci_baseline(rx, 2000u, OMCI_ACTION_MIB_UPLOAD_NEXT,
				     OMCI_CLASS_ONU_DATA, 0u, upload_cnt, NULL, 0u);
	assert(pon_omci_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
					   avc, sizeof(avc), &avc_len) == 0);
	assert(get_be16(&tx[8]) == 0u && get_be16(&tx[10]) == 0u);

	/* MIB Reset clears OLT entities but preserves CTC LOID auth attr 4 == 1 */
	rx_len = build_omci_baseline(rx, 2001u, OMCI_ACTION_MIB_RESET,
				     OMCI_CLASS_ONU_DATA, 0u, 0u, NULL, 0u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	rx_len = build_omci_baseline(rx, 2002u, OMCI_ACTION_GET,
				     OMCI_CLASS_EXTENDED_VLAN_TAGGING, 1u, 0x8000u, NULL, 0u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_UNKNOWN_INSTANCE);
	rx_len = build_omci_baseline(rx, 2003u, OMCI_ACTION_GET,
				     OMCI_CLASS_CTC_LOID_AUTH, 0u, 0x1000u, NULL, 0u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	assert(tx[11] == 1u);

	/* Vendor 65330 & 65346 */
	rx_len = build_omci_baseline(rx, 2010u, OMCI_ACTION_CREATE,
				     OMCI_CLASS_VENDOR_65330, 0u, 0u, NULL, 0u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	rx_len = build_omci_baseline(rx, 2011u, OMCI_ACTION_CREATE,
				     OMCI_CLASS_VENDOR_65346, 1u, 0u, NULL, 0u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);

	pon_omci_agent_destroy(agent);
}

static void provision_unicast_gem(pon_omci_agent_t *agent, uint16_t tcont_ent,
				  uint16_t alloc_id, uint16_t ctp_ent, uint16_t gem_id,
				  uint16_t iwtp_ent, uint16_t mapper_ent, uint8_t pbit_mask,
				  uint16_t bridge_ent, uint16_t vlan_id)
{
	uint8_t rx[128], tx[2048], avc[512];
	size_t rx_len, tx_len = 0u, avc_len = 0u;
	uint8_t alloc_b[2], ctp_p[13], iwtp_p[10], map_p[21], bp_p[14], vf_p[26];
	uint8_t b;

	put_be16(alloc_b, alloc_id);
	rx_len = build_omci_baseline(rx, (uint16_t)(10u + gem_id), OMCI_ACTION_SET,
				     OMCI_CLASS_TCONT, tcont_ent, 0x8000u, alloc_b, 2u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);

	memset(ctp_p, 0, sizeof(ctp_p));
	put_be16(&ctp_p[0], gem_id);
	put_be16(&ctp_p[2], tcont_ent);
	ctp_p[4] = 3u; /* bidirectional */
	rx_len = build_omci_baseline(rx, (uint16_t)(20u + gem_id), OMCI_ACTION_CREATE,
				     OMCI_CLASS_GEM_PORT_NETWORK_CTP, ctp_ent, 0u,
				     ctp_p, sizeof(ctp_p));
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);

	memset(iwtp_p, 0, sizeof(iwtp_p));
	put_be16(&iwtp_p[0], ctp_ent);
	iwtp_p[2] = 5u;
	rx_len = build_omci_baseline(rx, (uint16_t)(30u + gem_id), OMCI_ACTION_CREATE,
				     OMCI_CLASS_GEM_INTERWORKING_TP, iwtp_ent, 0u,
				     iwtp_p, sizeof(iwtp_p));
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);

	memset(map_p, 0xff, sizeof(map_p));
	put_be16(&map_p[0], 0xffffu);
	for (b = 0u; b < 8u; b++) {
		if ((pbit_mask & (1u << b)) != 0u)
			put_be16(&map_p[2u + b * 2u], iwtp_ent);
	}
	map_p[18] = 0u;
	map_p[19] = 0u;
	map_p[20] = 0u;
	rx_len = build_omci_baseline(rx, (uint16_t)(40u + gem_id), OMCI_ACTION_CREATE,
				     OMCI_CLASS_IEEE_8021P_MAPPER, mapper_ent, 0u,
				     map_p, sizeof(map_p));
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);

	memset(bp_p, 0, sizeof(bp_p));
	bp_p[3] = 3u; /* 802.1p mapper */
	put_be16(&bp_p[4], mapper_ent);
	rx_len = build_omci_baseline(rx, (uint16_t)(50u + gem_id), OMCI_ACTION_CREATE,
				     OMCI_CLASS_MAC_BRIDGE_PORT_CONFIG_DATA, bridge_ent, 0u,
				     bp_p, sizeof(bp_p));
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);

	if (vlan_id != 0u) {
		memset(vf_p, 0, sizeof(vf_p));
		put_be16(&vf_p[0], vlan_id);
		vf_p[24] = 0x03u;
		vf_p[25] = 1u;
		rx_len = build_omci_baseline(rx, (uint16_t)(60u + gem_id), OMCI_ACTION_CREATE,
					     OMCI_CLASS_VLAN_TAGGING_FILTER, bridge_ent, 0u,
					     vf_p, sizeof(vf_p));
		assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
				 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	}
}

static void test_omci_provisioning_and_eagain(void)
{
	pon_omci_config_t cfg = make_omci_cfg();
	pon_hal_ctx_t ctx;
	pon_omci_agent_t *agent;
	char resp[16384];
	uint8_t rx[128], tx[2048], avc[512];
	size_t rx_len, tx_len = 0u, avc_len = 0u;

	memset(&ctx, 0, sizeof(ctx));
	cfg.alloc_id_timeout = 1u;
	agent = pon_omci_agent_create("omci0", &cfg, &STUB_HAL, &ctx);
	assert(agent != NULL);
	assert(pon_omci_agent_next_timeout_ms(agent) == -1);
	assert(pon_omci_agent_ipc_handle(agent, "STATUS 1", resp, sizeof(resp)) == 0);
	assert(strstr(resp, "\"backend_state\":\"waiting-for-gem\"") != NULL);
	assert(!ctx.service_ready);

	/* Single unicast GEM -> promoted to PON_VLAN_ANY (0xffff), pbit 0xff */
	provision_unicast_gem(agent, 0x8000u, 256u, 1u, 1000u, 1u, 1u, 0xffu, 1u, 100u);
	assert(ctx.dp_configured && ctx.dp.count == 1u);
	assert(ctx.dp.entries[0].alloc_id == 256u);
	assert(ctx.dp.entries[0].gem_id == 1000u);
	assert(ctx.dp.entries[0].vlan_id == PON_VLAN_ANY);
	assert(ctx.dp.entries[0].pbit_mask == 0xffu);
	assert(!ctx.dp.entries[0].multicast);
	assert(ctx.service_ready);
	assert(pon_omci_agent_ipc_handle(agent, "STATUS 1", resp, sizeof(resp)) == 0);
	assert(strstr(resp, "\"backend_state\":\"applied\"") != NULL);
	assert(strstr(resp, "\"data_path_all_vlans\":true") != NULL);

	/* Add Class 281 multicast GEM + Class 309/310 IGMP upstream VLAN */
	{
		uint8_t mctp[13], miwtp[10], prof[26], acl[24], sub[10];

		memset(mctp, 0, sizeof(mctp));
		put_be16(&mctp[0], 4000u);
		put_be16(&mctp[2], 0xffffu);
		mctp[4] = 2u; /* downstream */
		rx_len = build_omci_baseline(rx, 500u, OMCI_ACTION_CREATE,
					     OMCI_CLASS_GEM_PORT_NETWORK_CTP, 0x120u, 0u,
					     mctp, sizeof(mctp));
		assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
				 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);

		memset(miwtp, 0, sizeof(miwtp));
		put_be16(&miwtp[0], 0x120u);
		rx_len = build_omci_baseline(rx, 501u, OMCI_ACTION_CREATE,
					     OMCI_CLASS_MULTICAST_GEM_INTERWORKING_TP, 0x220u, 0u,
					     miwtp, sizeof(miwtp));
		assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
				 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
		assert(ctx.dp.count == 2u);
		assert(ctx.dp.entries[1].multicast);
		assert(ctx.dp.entries[1].alloc_id == PON_ALLOC_ID_MULTICAST);
		assert(ctx.dp.entries[1].gem_id == 4000u);

		memset(prof, 0, sizeof(prof));
		put_be16(&prof[3], 85u);
		prof[5] = 1u; /* add TCI */
		rx_len = build_omci_baseline(rx, 502u, OMCI_ACTION_CREATE,
					     OMCI_CLASS_MULTICAST_OPERATIONS_PROFILE, 5u, 0u,
					     prof, sizeof(prof));
		assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
				 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);

		memset(acl, 0, sizeof(acl));
		put_be16(&acl[0], 1u);
		put_be16(&acl[4], 80u);
		rx_len = build_omci_extended(rx, 503u, OMCI_ACTION_SET_TABLE,
					     OMCI_CLASS_MULTICAST_OPERATIONS_PROFILE, 5u, 0x0200u,
					     acl, sizeof(acl));
		assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
				 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);

		memset(sub, 0, sizeof(sub));
		put_be16(&sub[1], 5u);
		rx_len = build_omci_baseline(rx, 504u, OMCI_ACTION_CREATE,
					     OMCI_CLASS_MULTICAST_SUBSCRIBER_CONFIG, 1u, 0u,
					     sub, sizeof(sub));
		assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
				 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);

		assert(pon_omci_agent_ipc_handle(agent, "STATUS 1", resp, sizeof(resp)) == 0);
		assert(strstr(resp, "\"multicast_vlan_ids\":[80]") != NULL);
		assert(strstr(resp, "\"igmp_upstream_vlan_ids\":[85]") != NULL);
		assert(strstr(resp, "\"igmp_upstream_tag_controls\":[1]") != NULL);
		assert(pon_omci_agent_ipc_handle(agent, "DATAPATH 1", resp, sizeof(resp)) == 0);
		assert(strstr(resp, "\"candidates\":[") != NULL);
		assert(strstr(resp, "\"entities\":[") != NULL);
	}

	/* Second GEM on non-overlapping VLAN 200 -> applied with concrete VIDs */
	provision_unicast_gem(agent, 0x8001u, 257u, 2u, 1001u, 2u, 2u, 0xffu, 2u, 200u);
	assert(ctx.service_ready);
	assert(pon_omci_agent_ipc_handle(agent, "STATUS 1", resp, sizeof(resp)) == 0);
	assert(strstr(resp, "\"backend_state\":\"applied\"") != NULL);
	assert(strstr(resp, "\"data_path_all_vlans\":false") != NULL);

	/* Third GEM on overlapping VLAN 200 + pbit -> ambiguous-gem-mapping */
	provision_unicast_gem(agent, 0x8002u, 258u, 3u, 1002u, 3u, 3u, 0x01u, 3u, 200u);
	assert(!ctx.service_ready);
	assert(pon_omci_agent_ipc_handle(agent, "STATUS 1", resp, sizeof(resp)) == 0);
	assert(strstr(resp, "\"backend_state\":\"ambiguous-gem-mapping\"") != NULL);

	/* Reset and test -EAGAIN deferred Alloc-ID wait -> timeout -> late success */
	rx_len = build_omci_baseline(rx, 600u, OMCI_ACTION_MIB_RESET,
				     OMCI_CLASS_ONU_DATA, 0u, 0u, NULL, 0u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	ctx.apply_rc = -EAGAIN;
	provision_unicast_gem(agent, 0x8000u, 300u, 1u, 1100u, 1u, 1u, 0xffu, 1u, 300u);
	assert(pon_omci_agent_next_timeout_ms(agent) == 1000);
	assert(!ctx.service_ready);
	assert(pon_omci_agent_ipc_handle(agent, "STATUS 1", resp, sizeof(resp)) == 0);
	assert(strstr(resp, "\"backend_state\":\"waiting-for-alloc-id\"") != NULL);

	/* Also verify Class 171 Extended VLAN rule extraction reports VID 400 */
	{
		uint8_t ev_create[3] = { 0x02u, 0x01u, 0x01u };
		uint8_t ev_row[16];
		uint32_t treat_word = (400u << 3);

		rx_len = build_omci_baseline(rx, 610u, OMCI_ACTION_CREATE,
					     OMCI_CLASS_EXTENDED_VLAN_TAGGING, 10u, 0u,
					     ev_create, sizeof(ev_create));
		assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
				 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
		memset(ev_row, 0, sizeof(ev_row));
		put_be16(&ev_row[0], 0x0001u);
		ev_row[12] = (uint8_t)(treat_word >> 24);
		ev_row[13] = (uint8_t)((treat_word >> 16) & 0xffu);
		ev_row[14] = (uint8_t)((treat_word >> 8) & 0xffu);
		ev_row[15] = (uint8_t)(treat_word & 0xffu);
		rx_len = build_omci_extended(rx, 611u, OMCI_ACTION_SET_TABLE,
					     OMCI_CLASS_EXTENDED_VLAN_TAGGING, 10u, 0x0400u,
					     ev_row, sizeof(ev_row));
		assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
				 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
		assert(pon_omci_agent_ipc_handle(agent, "STATUS 1", resp, sizeof(resp)) == 0);
		assert(strstr(resp, "400") != NULL);
	}

	{
		struct timespec ts = { .tv_sec = 1, .tv_nsec = 100000000L };

		while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
			;
	}
	pon_omci_agent_tick(agent);
	assert(pon_omci_agent_next_timeout_ms(agent) == 1000);
	assert(pon_omci_agent_ipc_handle(agent, "STATUS 1", resp, sizeof(resp)) == 0);
	assert(strstr(resp, "\"backend_state\":\"alloc-id-timeout\"") != NULL);

	ctx.apply_rc = 0;
	pon_omci_agent_tick(agent);
	assert(pon_omci_agent_next_timeout_ms(agent) == -1);
	assert(ctx.service_ready);
	assert(pon_omci_agent_ipc_handle(agent, "STATUS 1", resp, sizeof(resp)) == 0);
	assert(strstr(resp, "\"backend_state\":\"applied\"") != NULL);

	pon_omci_agent_destroy(agent);
}

static void test_omci_enhanced_security(void)
{
	pon_omci_config_t cfg = make_omci_cfg();
	pon_hal_ctx_t ctx;
	pon_omci_agent_t *agent;
	uint8_t rx[128], tx[2048], avc[512];
	size_t rx_len, tx_len = 0u, avc_len = 0u;
	uint8_t olt_row[17], one = 1u, zero = 0u;
	uint8_t olt_ch[1][16], onu_ch[1][16];
	uint8_t expected_onu_res[16], olt_res[16], expected_msk[16], zero_id[8] = { 0u };
	uint8_t seq0[2] = { 0u, 0u };
	uint8_t bcast[18];

	memset(&ctx, 0, sizeof(ctx));
	ctx.has_active_serial = true;
	memcpy(ctx.active_serial, "FHTT9988", 8u);
	agent = pon_omci_agent_create("omci0", &cfg, &STUB_HAL, &ctx);
	assert(agent != NULL);

	/* Step 1: write OLT challenge row 1, trigger attr 3 rising edge */
	olt_row[0] = 1u;
	for (size_t i = 0u; i < 16u; i++) {
		olt_ch[0][i] = (uint8_t)(0x10u + i);
		olt_row[1u + i] = olt_ch[0][i];
	}
	rx_len = build_omci_baseline(rx, 1u, OMCI_ACTION_SET,
				     OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u, 0x4000u,
				     olt_row, sizeof(olt_row));
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	rx_len = build_omci_baseline(rx, 2u, OMCI_ACTION_SET,
				     OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u, 0x2000u,
				     &one, 1u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	assert(avc_len == 88u);
	assert(avc[2] == OMCI_ACTION_AVC && get_be16(&avc[8]) == omci_attribute_bit(5u));
	assert(avc[44u + 2u] == OMCI_ACTION_AVC &&
	       get_be16(&avc[44u + 8u]) == omci_attribute_bit(6u));

	/* Read ONU challenge (attr 5) and auth result (attr 6) */
	rx_len = build_omci_baseline(rx, 3u, OMCI_ACTION_GET,
				     OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u,
				     omci_attribute_bit(5u), NULL, 0u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	assert(get_be32(&tx[11]) == 16u);
	rx_len = build_omci_baseline(rx, 4u, OMCI_ACTION_GET_NEXT,
				     OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u,
				     omci_attribute_bit(5u), seq0, 2u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	memcpy(onu_ch[0], &tx[11], 16u);

	assert(omci_sec_auth_result(olt_ch, onu_ch, 1u, zero_id, true, expected_onu_res) == 0);
	rx_len = build_omci_baseline(rx, 5u, OMCI_ACTION_GET,
				     OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u,
				     omci_attribute_bit(6u), NULL, 0u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	rx_len = build_omci_baseline(rx, 6u, OMCI_ACTION_GET_NEXT,
				     OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u,
				     omci_attribute_bit(6u), seq0, 2u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	assert(memcmp(&tx[11], expected_onu_res, 16u) == 0);

	/* Bad OLT auth result -> state 4, no MSK installed */
	memset(olt_row, 0xaa, sizeof(olt_row));
	olt_row[0] = 1u;
	rx_len = build_omci_baseline(rx, 7u, OMCI_ACTION_SET,
				     OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u,
				     omci_attribute_bit(7u), olt_row, sizeof(olt_row));
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	rx_len = build_omci_baseline(rx, 8u, OMCI_ACTION_SET,
				     OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u,
				     omci_attribute_bit(8u), &one, 1u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	assert(!ctx.msk_installed);
	assert(avc_len == 44u && avc[10] == 4u);

	/* Valid OLT auth result -> state 3, exact MSK installed */
	assert(omci_sec_auth_result(olt_ch, onu_ch, 1u, ctx.active_serial, false, olt_res) == 0);
	assert(omci_sec_msk(olt_ch, onu_ch, 1u, expected_msk) == 0);
	olt_row[0] = 1u;
	memcpy(&olt_row[1], olt_res, 16u);
	rx_len = build_omci_baseline(rx, 9u, OMCI_ACTION_SET,
				     OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u,
				     omci_attribute_bit(7u), olt_row, sizeof(olt_row));
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	rx_len = build_omci_baseline(rx, 10u, OMCI_ACTION_SET,
				     OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u,
				     omci_attribute_bit(8u), &zero, 1u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	rx_len = build_omci_baseline(rx, 11u, OMCI_ACTION_SET,
				     OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u,
				     omci_attribute_bit(8u), &one, 1u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	assert(ctx.msk_installed);
	assert(memcmp(ctx.msk, expected_msk, 16u) == 0);
	assert(avc_len == 44u && avc[10] == 3u);

	/* Broadcast key table: set, delete, clear, reserved error */
	memset(bcast, 0x50, sizeof(bcast));
	bcast[0] = 0x00u;
	bcast[1] = 0x40u;
	rx_len = build_omci_baseline(rx, 12u, OMCI_ACTION_SET,
				     OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u,
				     omci_attribute_bit(11u), bcast, sizeof(bcast));
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	bcast[0] = 0x03u;
	rx_len = build_omci_baseline(rx, 13u, OMCI_ACTION_SET,
				     OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u,
				     omci_attribute_bit(11u), bcast, sizeof(bcast));
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_ATTRIBUTE_FAILED);
	bcast[0] = 0x02u;
	rx_len = build_omci_baseline(rx, 14u, OMCI_ACTION_SET,
				     OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u,
				     omci_attribute_bit(11u), bcast, sizeof(bcast));
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_SUCCESS);
	pon_omci_agent_destroy(agent);

	/* Disabled enhanced security -> RESULT_UNKNOWN_ME */
	cfg.disable_enhanced_security = true;
	agent = pon_omci_agent_create("omci0", &cfg, &STUB_HAL, &ctx);
	assert(agent != NULL);
	rx_len = build_omci_baseline(rx, 1u, OMCI_ACTION_SET,
				     OMCI_CLASS_ENHANCED_SECURITY_CONTROL, 0u,
				     0x8000u, &one, 1u);
	assert(send_omci(agent, rx, rx_len, tx, sizeof(tx), &tx_len,
			 avc, sizeof(avc), &avc_len) == OMCI_RESULT_UNKNOWN_ME);
	pon_omci_agent_destroy(agent);
}

static size_t build_oam_frame(uint8_t *out, uint8_t code,
			      const uint8_t *payload, size_t len)
{
	const uint8_t src[6] = { 0x00u, 0x11u, 0x22u, 0x33u, 0x44u, 0x55u };
	size_t out_len = 0u;

	assert(oam_pdu_build(src, OAM_FLAGS_STABLE, code, payload, len,
			     out, 2048u, &out_len) == 0);
	return out_len;
}

static pon_oam_config_t make_oam_cfg(const char *op, bool huawei_compat, bool force_ready)
{
	pon_oam_config_t cfg;

	memset(&cfg, 0, sizeof(cfg));
	snprintf(cfg.operator_mode, sizeof(cfg.operator_mode), "%s", op);
	cfg.ctc_oui[0] = 0x11u;
	cfg.ctc_oui[1] = 0x11u;
	cfg.ctc_oui[2] = 0x11u;
	cfg.ctc_versions[0] = 0x21u;
	cfg.ctc_versions[1] = 0x30u;
	cfg.ctc_versions_len = 2u;
	memcpy(cfg.vendor_id, "TEST", 4u);
	cfg.vendor_id_len = 4u;
	memcpy(cfg.hw_version, "627.A", 5u);
	cfg.hw_version_len = 5u;
	memcpy(cfg.sw_version, "V3R016C10S135", 13u);
	cfg.sw_version_len = 13u;
	memcpy(cfg.fw_version, "FW123", 5u);
	cfg.fw_version_len = 5u;
	memcpy(cfg.region_code, "TEST_REGION_01", 14u);
	cfg.region_code_len = 14u;
	cfg.chipset_id_set = true;
	memcpy(cfg.chipset_id, "\x01\x02\x03\x04\x05\x06\x07\x08", 8u);
	memcpy(cfg.auth_info, "\x31\x4c\x7e\x0d\x19\xc8\x3f\x67\x00\x37", 10u);
	memcpy(cfg.loid, "MYLOID", 6u);
	cfg.loid_len = 6u;
	memcpy(cfg.loid_password, "SECRET", 6u);
	cfg.loid_password_len = 6u;
	cfg.ge_ports = 4u;
	cfg.huawei_compat = huawei_compat;
	cfg.force_service_ready = force_ready;
	return cfg;
}

static void negotiate_ctc(pon_oam_agent_t *agent)
{
	uint8_t local_tlv[16] = { 0x01u, 16u, 1u, 0u, 1u, 0u, 0x08u, 0x05u, 0xdcu };
	uint8_t offer[16 + 11 + 1];
	uint8_t accept[16 + 7 + 1];
	uint8_t rx[2048], tx[2048];
	size_t rx_len, tx_len = 0u;

	memcpy(offer, local_tlv, 16u);
	memcpy(&offer[16], "\xfe\x0b\x11\x11\x11\x01\x00\x11\x11\x11\x30", 11u);
	offer[27] = 0x00u;
	rx_len = build_oam_frame(rx, OAM_CODE_INFORMATION, offer, sizeof(offer));
	assert(pon_oam_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len) == 0);
	assert(tx_len == 66u);
	assert(memcmp(tx, "\x01\x80\xc2\x00\x00\x02", 6u) == 0);
	assert(get_be16(&tx[12]) == 0x8809u && tx[14] == 0x03u);

	memcpy(accept, local_tlv, 16u);
	memcpy(&accept[16], "\xfe\x07\x11\x11\x11\x01\x30", 7u);
	accept[23] = 0x00u;
	rx_len = build_oam_frame(rx, OAM_CODE_INFORMATION, accept, sizeof(accept));
	assert(pon_oam_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len) == 0);
	assert(tx_len == 60u);
	assert(tx[18u + 32u + 6u] == 0x30u);
}

static void test_oam_ieee_and_ctc(void)
{
	const uint8_t mac[6] = { 0x80u, 0xd4u, 0xa5u, 0x4du, 0x5cu, 0x17u };
	pon_hal_ctx_t ctx;
	pon_oam_config_t cfg;
	pon_oam_agent_t *agent;
	uint8_t rx[2048], tx[2048];
	size_t rx_len, tx_len = 0u;
	char resp[8192];

	/* IEEE-only mode */
	memset(&ctx, 0, sizeof(ctx));
	cfg = make_oam_cfg("ieee", false, false);
	agent = pon_oam_agent_create("oam0", mac, &cfg, &STUB_HAL, &ctx);
	assert(agent != NULL);
	{
		uint8_t info[17] = { 0x01u, 16u, 1u, 0u, 1u, 0u, 0x08u, 0x05u, 0xdcu };

		rx_len = build_oam_frame(rx, OAM_CODE_INFORMATION, info, sizeof(info));
		assert(pon_oam_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len) == 0);
		assert(tx_len == 60u);
		rx_len = build_oam_frame(rx, OAM_CODE_EVENT_NOTIFICATION, info, 4u);
		assert(pon_oam_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len) == 0);
		assert(tx_len == 0u);
		rx_len = build_oam_frame(rx, OAM_CODE_VARIABLE_REQUEST, info, 4u);
		assert(pon_oam_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len) == 0);
		assert(tx_len == 0u);
		rx_len = build_oam_frame(rx, OAM_CODE_LOOPBACK_CONTROL, info, 4u);
		assert(pon_oam_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len) == 0);
		assert(tx_len == 0u);
	}
	pon_oam_agent_on_line_down(agent);
	assert(pon_oam_agent_ipc_handle(agent, "STATUS 1", resp, sizeof(resp)) == 0);
	assert(strstr(resp, "\"ieee_discovery_completed\":true") != NULL);
	assert(strstr(resp, "\"event_rx\":1") != NULL);
	pon_oam_agent_destroy(agent);

	/* CTC standard mode + auth + VLAN */
	memset(&ctx, 0, sizeof(ctx));
	cfg = make_oam_cfg("ctc", false, false);
	agent = pon_oam_agent_create("oam0", mac, &cfg, &STUB_HAL, &ctx);
	negotiate_ctc(agent);
	assert(!ctx.service_ready);
	{
		const uint8_t auth_req[] = { 0x11, 0x11, 0x11, 0x05, 0x01, 0x00, 0x01, 0x01 };
		const uint8_t auth_ok[] = { 0x11, 0x11, 0x11, 0x05, 0x03, 0x00, 0x00 };
		const uint8_t auth_nak_req[] = { 0x11, 0x11, 0x11, 0x05, 0x01, 0x00, 0x01, 0x09 };
		const uint8_t get_all[] = {
			0x11, 0x11, 0x11, 0x01,
			0xc7, 0x00, 0x01,
			0xc7, 0x00, 0x02,
			0xc7, 0x00, 0x03,
			0xc7, 0x00, 0x04,
			0xc7, 0x00, 0x05,
			0xc7, 0x00, 0x07,
			0xc7, 0x00, 0x0c,
			0x00
		};
		const uint8_t vlan_set1[] = {
			0x11, 0x11, 0x11, 0x03,
			0x36, 0x00, 0x01, 0x01, 0x01,
			0xc7, 0x00, 0x21, 0x05, 0x01, 0x00, 0x00, 0x00, 0x64,
			0x00
		};
		const uint8_t vlan_set2_trans[] = {
			0x11, 0x11, 0x11, 0x03,
			0x37, 0x00, 0x01, 0x04, 0x00, 0x00, 0x00, 0x02,
			0xc7, 0x00, 0x21, 0x05, 0x00, 0x00, 0x00, 0x00, 0xc8,
			0x00
		};

		/* Auth NAK for unknown type */
		rx_len = build_oam_frame(rx, OAM_CODE_ORGANIZATION_SPECIFIC,
					 auth_nak_req, sizeof(auth_nak_req));
		assert(pon_oam_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len) == 0);
		assert(tx[18u + 7u] == 0x02u);

		/* Auth LOID + PW: right-aligned 24B LOID, left-aligned 12B PW */
		rx_len = build_oam_frame(rx, OAM_CODE_ORGANIZATION_SPECIFIC,
					 auth_req, sizeof(auth_req));
		assert(pon_oam_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len) == 0);
		assert(tx[18u + 7u] == 0x01u);
		assert(memcmp(&tx[18u + 8u + 18u], "MYLOID", 6u) == 0);
		assert(memcmp(&tx[18u + 8u + 24u], "SECRET\0", 7u) == 0);

		rx_len = build_oam_frame(rx, OAM_CODE_ORGANIZATION_SPECIFIC,
					 auth_ok, sizeof(auth_ok));
		assert(pon_oam_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len) == 0);
		assert(tx_len == 0u);
		assert(ctx.service_ready);

		rx_len = build_oam_frame(rx, OAM_CODE_ORGANIZATION_SPECIFIC,
					 get_all, sizeof(get_all));
		assert(pon_oam_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len) == 0);
		assert(tx[18u + 7u] == 8u); /* non-Huawei SN is 8 bytes */

		rx_len = build_oam_frame(rx, OAM_CODE_ORGANIZATION_SPECIFIC,
					 vlan_set1, sizeof(vlan_set1));
		assert(pon_oam_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len) == 0);
		rx_len = build_oam_frame(rx, OAM_CODE_ORGANIZATION_SPECIFIC,
					 vlan_set2_trans, sizeof(vlan_set2_trans));
		assert(pon_oam_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len) == 0);

		assert(pon_oam_agent_ipc_handle(agent, "STATUS 1", resp, sizeof(resp)) == 0);
		assert(strstr(resp, "\"authentication_status\":\"accepted\"") != NULL);
		assert(strstr(resp, "\"vlan_ids\":[100]") != NULL);
		assert(strstr(resp, "\"vlan_mode\":0") != NULL);
		assert(pon_oam_agent_ipc_handle(agent, "DATAPATH 1", resp, sizeof(resp)) == 0);
		assert(strstr(resp, "\"service_ready\":true") != NULL);
		assert(pon_oam_agent_ipc_handle(agent, "EVENTS 1 0", resp, sizeof(resp)) == 0);
		assert(strstr(resp, "result=0x80") != NULL);
	}
	pon_oam_agent_destroy(agent);

	/* Huawei compat + force_service_ready */
	memset(&ctx, 0, sizeof(ctx));
	ctx.has_active_serial = true;
	memcpy(ctx.active_serial, "HWTC4D5C", 8u);
	cfg = make_oam_cfg("ctc", true, true);
	agent = pon_oam_agent_create("oam0", mac, &cfg, &STUB_HAL, &ctx);
	negotiate_ctc(agent);
	assert(ctx.service_ready); /* force_service_ready */
	{
		const uint8_t get_hw[] = {
			0x11, 0x11, 0x11, 0x01,
			0xc7, 0x00, 0x01,
			0xc7, 0x00, 0x02,
			0xc7, 0x00, 0x05,
			0x00
		};
		const uint8_t set_legacy[] = {
			0x11, 0x11, 0x11, 0x03,
			0x36, 0x00, 0x01, 0x01, 0x01,
			0xc7, 0x00, 0x12, 0x01, 0x00,
			0x00
		};
		const uint8_t priv_oui[] = { 0x00, 0x0f, 0x3e, 0x01, 0xaa, 0xbb, 0xcc };

		rx_len = build_oam_frame(rx, OAM_CODE_ORGANIZATION_SPECIFIC,
					 get_hw, sizeof(get_hw));
		assert(pon_oam_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len) == 0);
		assert(tx[18u + 7u] == 54u);
		assert(memcmp(&tx[18u + 8u], "HWTC4D5C", 8u) == 0);
		assert(memcmp(&tx[18u + 8u + 8u], mac, 6u) == 0);
		assert(memcmp(&tx[18u + 8u + 16u], "627.A\0", 6u) == 0);
		assert(memcmp(&tx[18u + 8u + 25u], "V3R016C10S135", 13u) == 0);
		assert(memcmp(&tx[18u + 8u + 40u], "TEST_REGION_01", 14u) == 0);
		/* c7/0002 = 0x0001 right after 54-byte TLV */
		assert(tx[18u + 8u + 54u + 3u] == 2u);
		assert(tx[18u + 8u + 54u + 4u] == 0x00u && tx[18u + 8u + 54u + 5u] == 0x01u);
		/* c7/0005 = auth_info */
		assert(tx[18u + 8u + 54u + 6u + 3u] == 10u);
		assert(memcmp(&tx[18u + 8u + 54u + 6u + 4u], cfg.auth_info, 10u) == 0);

		rx_len = build_oam_frame(rx, OAM_CODE_ORGANIZATION_SPECIFIC,
					 set_legacy, sizeof(set_legacy));
		assert(pon_oam_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len) == 0);
		assert(tx[18u + 4u + 5u + 3u] == 0x80u);

		rx_len = build_oam_frame(rx, OAM_CODE_ORGANIZATION_SPECIFIC,
					 priv_oui, sizeof(priv_oui));
		assert(pon_oam_agent_handle_frame(agent, rx, rx_len, tx, sizeof(tx), &tx_len) == 0);
		assert(memcmp(&tx[18u], "\x00\x0f\x3e\x02\xaa\xbb\xcc", 7u) == 0);
	}
	pon_oam_agent_destroy(agent);
}

static uint32_t xorshift32(uint32_t *state)
{
	uint32_t x = *state;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*state = x;
	return x;
}

static void test_fuzz_malformed_pdus(void)
{
	pon_omci_config_t omci_cfg = make_omci_cfg();
	pon_oam_config_t oam_cfg = make_oam_cfg("ctc", true, false);
	const uint8_t mac[6] = { 0x02u, 0x00u, 0x00u, 0x00u, 0x00u, 0x01u };
	pon_hal_ctx_t ctx;
	pon_omci_agent_t *omci;
	pon_oam_agent_t *oam;
	uint8_t rx[2048], tx[2048], avc[512];
	size_t tx_len, avc_len;
	uint32_t rng = 0x5a17c3e9u;
	size_t len;
	int iter;

	memset(&ctx, 0, sizeof(ctx));
	omci = pon_omci_agent_create("omci0", &omci_cfg, &STUB_HAL, &ctx);
	oam = pon_oam_agent_create("oam0", mac, &oam_cfg, &STUB_HAL, &ctx);
	assert(omci && oam);

	/* All short lengths 0..63 */
	for (len = 0u; len < 64u; len++) {
		memset(rx, 0xfe, len);
		assert(pon_omci_agent_handle_frame(omci, rx, len, tx, sizeof(tx), &tx_len,
						   avc, sizeof(avc), &avc_len) == 0);
		assert(pon_oam_agent_handle_frame(oam, rx, len, tx, sizeof(tx), &tx_len) == 0);
	}

	/* Malformed extended OMCI lengths */
	memset(rx, 0, sizeof(rx));
	rx[3] = OMCI_DEVICE_ID_EXTENDED;
	put_be16(&rx[8], 2000u);
	assert(pon_omci_agent_handle_frame(omci, rx, 2010u, tx, sizeof(tx), &tx_len,
					   avc, sizeof(avc), &avc_len) == 0);
	assert(tx_len == 0u);

	/* Deterministic PRNG fuzz corpus */
	for (iter = 0; iter < 2000; iter++) {
		size_t flen = (size_t)(xorshift32(&rng) % 200u);
		size_t i;

		for (i = 0u; i < flen; i++)
			rx[i] = (uint8_t)(xorshift32(&rng) & 0xffu);
		if (iter % 3 == 0 && flen >= 44u) {
			rx[3] = OMCI_DEVICE_ID_BASELINE;
			flen = 44u;
		} else if (iter % 3 == 1 && flen >= 12u) {
			rx[3] = OMCI_DEVICE_ID_EXTENDED;
			put_be16(&rx[8], (uint16_t)(flen - 10u));
		} else if (flen >= 18u) {
			rx[12] = 0x88u;
			rx[13] = 0x09u;
			rx[14] = 0x03u;
			if (iter % 2 == 0) {
				rx[17] = OAM_CODE_ORGANIZATION_SPECIFIC;
				if (flen >= 22u) {
					rx[18] = 0x11u;
					rx[19] = 0x11u;
					rx[20] = 0x11u;
				}
			}
		}
		assert(pon_omci_agent_handle_frame(omci, rx, flen, tx, sizeof(tx), &tx_len,
						   avc, sizeof(avc), &avc_len) == 0);
		assert(pon_oam_agent_handle_frame(oam, rx, flen, tx, sizeof(tx), &tx_len) == 0);
	}

	pon_omci_agent_destroy(omci);
	pon_oam_agent_destroy(oam);
}

int main(void)
{
	test_omci_schema_invariants();
	test_omci_framing_and_cache();
	test_omci_crud_upload_reset_and_loid();
	test_omci_provisioning_and_eagain();
	test_omci_enhanced_security();
	test_oam_ieee_and_ctc();
	test_fuzz_malformed_pdus();
	printf("test_proto: all tests passed\n");
	return 0;
}

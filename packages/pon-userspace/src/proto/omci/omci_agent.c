/* SPDX-License-Identifier: GPL-2.0-only */
#include "omci_internal.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pon/proto.h"

typedef struct {
	bool valid;
	uint8_t req[OMCI_EXTENDED_MAX_PDU_LEN];
	size_t req_len;
	omci_response_t resp;
} omci_cache_entry_t;

typedef struct {
	bool valid;
	uint16_t tci;
	uint8_t action;
	uint16_t class_id;
	uint16_t entity_id;
	uint16_t attribute_mask;
	bool has_result;
	uint8_t result;
} omci_tx_record_t;

struct pon_omci_agent {
	char ctrl_ifname[32];
	pon_omci_config_t cfg;
	bool loid_configured;
	const pon_hal_ops_t *hal;
	pon_hal_ctx_t *hal_ctx;
	omci_mib_t mib;
	omci_prov_snapshot_t prov;
	omci_backend_t backend;
	pon_event_log_t events;

	omci_cache_entry_t cache[OMCI_CACHE_SIZE];
	size_t cache_head;
	size_t cache_count;

	uint64_t rx_messages;
	uint64_t tx_messages;
	uint64_t parse_errors;
	bool has_auth_status;
	uint8_t auth_status;
	const char *auth_meaning;
	omci_tx_record_t last_tx;
};

static const char *ctc_auth_status_name(uint8_t status)
{
	switch (status) {
	case 0u: return "not-authenticated";
	case 1u: return "accepted";
	case 2u: return "loid-not-found";
	case 3u: return "password-mismatch";
	case 4u: return "loid-conflict";
	default: return "reserved-status";
	}
}

static void cache_clear(pon_omci_agent_t *agent)
{
	size_t i;

	for (i = 0u; i < OMCI_CACHE_SIZE; i++)
		agent->cache[i].valid = false;
	agent->cache_head = 0u;
	agent->cache_count = 0u;
}

static const omci_response_t *cache_lookup(const pon_omci_agent_t *agent,
					   const uint8_t *frame, size_t len)
{
	size_t i;

	if (len > OMCI_EXTENDED_MAX_PDU_LEN)
		return NULL;
	for (i = 0u; i < agent->cache_count; i++) {
		size_t idx = (agent->cache_head + i) % OMCI_CACHE_SIZE;
		const omci_cache_entry_t *e = &agent->cache[idx];

		if (e->valid && e->req_len == len && memcmp(e->req, frame, len) == 0)
			return &e->resp;
	}
	return NULL;
}

static void cache_insert(pon_omci_agent_t *agent, const uint8_t *frame,
			 size_t len, const omci_response_t *resp)
{
	size_t slot;

	if (len > OMCI_EXTENDED_MAX_PDU_LEN)
		return;
	if (agent->cache_count < OMCI_CACHE_SIZE) {
		slot = (agent->cache_head + agent->cache_count) % OMCI_CACHE_SIZE;
		agent->cache_count++;
	} else {
		slot = agent->cache_head;
		agent->cache_head = (agent->cache_head + 1u) % OMCI_CACHE_SIZE;
	}
	agent->cache[slot].valid = true;
	memcpy(agent->cache[slot].req, frame, len);
	agent->cache[slot].req_len = len;
	agent->cache[slot].resp = *resp;
}

static void refresh_active_serial(pon_omci_agent_t *agent)
{
	pon_hw_identity_t hw;

	if (!agent->hal || !agent->hal->read_hw_identity || !agent->hal_ctx)
		return;
	memset(&hw, 0, sizeof(hw));
	if (agent->hal->read_hw_identity(agent->hal_ctx, &hw) == 0 && hw.has_active_serial)
		omci_mib_set_onu_serial(&agent->mib, hw.active_serial);
}

pon_omci_agent_t *pon_omci_agent_create(const char *ctrl_ifname,
					const pon_omci_config_t *cfg,
					const pon_hal_ops_t *hal,
					pon_hal_ctx_t *hal_ctx)
{
	pon_omci_agent_t *agent;
	pon_omci_config_t local_cfg;

	if (!cfg)
		return NULL;
	agent = calloc(1u, sizeof(*agent));
	if (!agent)
		return NULL;

	snprintf(agent->ctrl_ifname, sizeof(agent->ctrl_ifname), "%s",
		 ctrl_ifname ? ctrl_ifname : "");
	local_cfg = *cfg;
	agent->cfg = local_cfg;
	agent->loid_configured = (cfg->loid_len > 0u);
	agent->hal = hal;
	agent->hal_ctx = hal_ctx;
	agent->auth_meaning = "not-reported";
	pon_event_log_init(&agent->events);

	/* Prefer live active serial from HAL before building factory MIB entities. */
	if (hal && hal->read_hw_identity && hal_ctx) {
		pon_hw_identity_t hw;

		memset(&hw, 0, sizeof(hw));
		if (hal->read_hw_identity(hal_ctx, &hw) == 0 && hw.has_active_serial) {
			memcpy(agent->cfg.serial_number, hw.active_serial, 8u);
			agent->cfg.serial_number_len = 8u;
		}
	}

	if (omci_mib_init(&agent->mib, &agent->cfg) != 0) {
		free(agent);
		return NULL;
	}

	omci_backend_init(&agent->backend, hal, hal_ctx, agent->cfg.alloc_id_timeout);
	omci_prov_build_snapshot(&agent->mib, &agent->prov);
	omci_backend_reconcile(&agent->backend, &agent->prov);
	pon_event_log_push(&agent->events, "lifecycle", "OMCI agent started");
	return agent;
}

void pon_omci_agent_destroy(pon_omci_agent_t *agent)
{
	if (!agent)
		return;
	omci_mib_destroy(&agent->mib);
	free(agent);
}

void pon_omci_agent_on_line_down(pon_omci_agent_t *agent)
{
	if (!agent)
		return;
	/* Retransmissions never span a line down; the MIB itself is retained. */
	cache_clear(agent);
}

void pon_omci_agent_tick(pon_omci_agent_t *agent)
{
	if (!agent)
		return;
	omci_prov_build_snapshot(&agent->mib, &agent->prov);
	omci_backend_reconcile(&agent->backend, &agent->prov);
}

int pon_omci_agent_next_timeout_ms(const pon_omci_agent_t *agent)
{
	if (!agent)
		return -1;
	return omci_backend_next_timeout_ms(&agent->backend);
}

int pon_omci_agent_handle_frame(pon_omci_agent_t *agent,
				const uint8_t *rx_buf,
				size_t rx_len,
				uint8_t *tx_buf,
				size_t tx_cap,
				size_t *tx_len,
				uint8_t *avc_buf,
				size_t avc_cap,
				size_t *avc_len)
{
	omci_request_t req;
	omci_response_t resp;
	const omci_response_t *cached;
	omci_avc_t avcs[OMCI_MAX_AVCS];
	size_t avc_count = 0u;
	bool retransmission = false;
	char err[128];

	if (!agent || (!rx_buf && rx_len > 0u))
		return -EINVAL;
	if (tx_len)
		*tx_len = 0u;
	if (avc_len)
		*avc_len = 0u;

	if (omci_request_parse(rx_buf, rx_len, &req, err, sizeof(err)) != 0) {
		agent->parse_errors++;
		pon_event_log_push(&agent->events, "parse-error", "%s", err);
		return 0;
	}

	agent->rx_messages++;
	agent->last_tx.valid = true;
	agent->last_tx.tci = req.tci;
	agent->last_tx.action = req.action;
	agent->last_tx.class_id = req.class_id;
	agent->last_tx.entity_id = req.entity_id;
	agent->last_tx.attribute_mask = req.attribute_mask;
	agent->last_tx.has_result = false;
	agent->last_tx.result = 0u;
	pon_event_log_push(&agent->events, "rx",
			   "tci=0x%04x action=0x%02x class=%u entity=%u %s=0x%04x",
			   req.tci, req.action, req.class_id, req.entity_id,
			   omci_request_selector_name(&req), req.attribute_mask);

	/* CTC LOID Authentication attribute 4 carries the OLT authentication result. */
	if (req.action == OMCI_ACTION_SET &&
	    req.class_id == OMCI_CLASS_CTC_LOID_AUTH &&
	    req.entity_id == 0u &&
	    req.attribute_mask == 0x1000u &&
	    req.content_len >= 1u) {
		agent->has_auth_status = true;
		agent->auth_status = req.content[0];
		agent->auth_meaning = ctc_auth_status_name(agent->auth_status);
		pon_event_log_push(&agent->events, "authentication",
				   "status=%u meaning=%s",
				   agent->auth_status, agent->auth_meaning);
	}

	cached = cache_lookup(agent, rx_buf, rx_len);
	if (cached) {
		resp = *cached;
		retransmission = true;
	} else {
		uint8_t msk[16];
		int rc;

		refresh_active_serial(agent);
		rc = omci_mib_dispatch(&agent->mib, &req, &resp);
		if (rc != 0)
			return rc;

		if (omci_mib_take_pending_msk(&agent->mib, msk)) {
			bool installed = false;

			if (agent->hal && agent->hal->install_omci_msk && agent->hal_ctx)
				installed = (agent->hal->install_omci_msk(agent->hal_ctx, msk) == 0);
			omci_mib_complete_msk_install(&agent->mib, installed);
			pon_event_log_push(&agent->events, "security",
					   installed ? "enhanced security MSK accepted"
						     : "enhanced security MSK install failed");
		}
		avc_count = omci_mib_take_avcs(&agent->mib, avcs);
		omci_prov_build_snapshot(&agent->mib, &agent->prov);
		omci_backend_reconcile(&agent->backend, &agent->prov);
		cache_insert(agent, rx_buf, rx_len, &resp);
	}

	if (resp.len > 0u) {
		if (!tx_buf || resp.len > tx_cap)
			return -ENOBUFS;
		memcpy(tx_buf, resp.data, resp.len);
		if (tx_len)
			*tx_len = resp.len;
	}

	if (avc_count > 0u) {
		size_t needed = avc_count * OMCI_BASELINE_LEN;
		size_t i;

		if (!avc_buf || needed > avc_cap)
			return -ENOBUFS;
		for (i = 0u; i < avc_count; i++) {
			(void)omci_resp_avc(0u, avcs[i].class_id, avcs[i].entity_id,
					    avcs[i].attribute_mask, avcs[i].value,
					    avcs[i].value_len,
					    avc_buf + (i * OMCI_BASELINE_LEN));
		}
		if (avc_len)
			*avc_len = needed;
	}

	agent->tx_messages++;
	agent->last_tx.has_result = resp.has_result;
	agent->last_tx.result = resp.result;
	if (resp.has_result) {
		pon_event_log_push(&agent->events, "tx",
				   "tci=0x%04x action=0x%02x class=%u entity=%u result=0x%02x retransmission=%s",
				   req.tci, req.action, req.class_id, req.entity_id,
				   resp.result, retransmission ? "true" : "false");
	} else {
		pon_event_log_push(&agent->events, "tx",
				   "tci=0x%04x action=0x%02x class=%u entity=%u result=none retransmission=%s",
				   req.tci, req.action, req.class_id, req.entity_id,
				   retransmission ? "true" : "false");
	}
	return 0;
}

/* Returns -1 unknown, 0 down, 1 up. */
static int read_carrier(const char *ifname)
{
	char path[96];
	char buf[8];
	FILE *fp;
	size_t n;

	if (!ifname || ifname[0] == '\0')
		return -1;
	snprintf(path, sizeof(path), "/sys/class/net/%s/carrier", ifname);
	fp = fopen(path, "r");
	if (!fp)
		return -1;
	n = fread(buf, 1u, sizeof(buf) - 1u, fp);
	fclose(fp);
	if (n == 0u)
		return -1;
	buf[n] = '\0';
	if (buf[0] == '0')
		return 0;
	if (buf[0] == '1')
		return 1;
	return -1;
}

static void append_fmt(char *buf, size_t cap, size_t *pos, const char *fmt, ...)
	__attribute__((format(printf, 4, 5)));

static void append_fmt(char *buf, size_t cap, size_t *pos, const char *fmt, ...)
{
	va_list ap;
	int n;

	if (*pos >= cap)
		return;
	va_start(ap, fmt);
	n = vsnprintf(buf + *pos, cap - *pos, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if ((size_t)n >= cap - *pos)
		*pos = cap - 1u;
	else
		*pos += (size_t)n;
}

static void append_json_str(char *buf, size_t cap, size_t *pos, const char *s)
{
	const unsigned char *p = (const unsigned char *)(s ? s : "");

	append_fmt(buf, cap, pos, "\"");
	while (*p && *pos + 6u < cap) {
		unsigned char c = *p++;

		if (c == '"')
			append_fmt(buf, cap, pos, "\\\"");
		else if (c == '\\')
			append_fmt(buf, cap, pos, "\\\\");
		else if (c == '\n')
			append_fmt(buf, cap, pos, "\\n");
		else if (c == '\r')
			append_fmt(buf, cap, pos, "\\r");
		else if (c == '\t')
			append_fmt(buf, cap, pos, "\\t");
		else if (c < 0x20u)
			append_fmt(buf, cap, pos, "\\u%04x", c);
		else {
			buf[(*pos)++] = (char)c;
			buf[*pos] = '\0';
		}
	}
	append_fmt(buf, cap, pos, "\"");
}

static void append_u16_array(char *buf, size_t cap, size_t *pos,
			     const uint16_t *arr, size_t count)
{
	size_t i;

	append_fmt(buf, cap, pos, "[");
	for (i = 0u; i < count; i++)
		append_fmt(buf, cap, pos, "%s%u", (i == 0u) ? "" : ",", arr[i]);
	append_fmt(buf, cap, pos, "]");
}

static void append_u8_array(char *buf, size_t cap, size_t *pos,
			    const uint8_t *arr, size_t count)
{
	size_t i;

	append_fmt(buf, cap, pos, "[");
	for (i = 0u; i < count; i++)
		append_fmt(buf, cap, pos, "%s%u", (i == 0u) ? "" : ",", arr[i]);
	append_fmt(buf, cap, pos, "]");
}

static void format_status_json(const pon_omci_agent_t *agent, char *buf, size_t cap)
{
	int carrier = read_carrier(agent->ctrl_ifname);
	bool dp_active = (carrier != 0);
	const char *carrier_str = (carrier == 1) ? "true" : (carrier == 0 ? "false" : "null");
	const char *be_state = dp_active
		? (agent->backend.state ? agent->backend.state : "waiting-for-gem")
		: "inactive";
	size_t pos = 0u;

	buf[0] = '\0';
	append_fmt(buf, cap, &pos, "{\"protocol_version\":1,\"interface\":");
	append_json_str(buf, cap, &pos, agent->ctrl_ifname);
	append_fmt(buf, cap, &pos,
		   ",\"channel_available\":%s,\"loid_configured\":%s,\"authentication_status\":",
		   carrier_str, agent->loid_configured ? "true" : "false");
	if (agent->has_auth_status)
		append_fmt(buf, cap, &pos, "%u", agent->auth_status);
	else
		append_fmt(buf, cap, &pos, "null");
	append_fmt(buf, cap, &pos, ",\"authentication_meaning\":");
	append_json_str(buf, cap, &pos, agent->auth_meaning);
	append_fmt(buf, cap, &pos, ",\"olt_vendor_id\":");
	append_json_str(buf, cap, &pos, agent->prov.olt_vendor_id);
	append_fmt(buf, cap, &pos, ",\"olt_equipment_id\":");
	append_json_str(buf, cap, &pos, agent->prov.olt_equipment_id);
	append_fmt(buf, cap, &pos, ",\"olt_version\":");
	append_json_str(buf, cap, &pos, agent->prov.olt_version);
	append_fmt(buf, cap, &pos,
		   ",\"rx_messages\":%llu,\"tx_messages\":%llu,\"parse_errors\":%llu,"
		   "\"tcont_count\":%zu,\"gem_port_count\":%zu,"
		   "\"gem_iwtp_count\":%zu,\"vlan_rule_count\":%zu,\"vlan_ids\":",
		   (unsigned long long)agent->rx_messages,
		   (unsigned long long)agent->tx_messages,
		   (unsigned long long)agent->parse_errors,
		   agent->prov.configured_tconts,
		   agent->prov.gem_ports,
		   agent->prov.gem_interworking_tps,
		   agent->prov.vlan_rules);
	append_u16_array(buf, cap, &pos, agent->prov.vlan_ids, agent->prov.vlan_id_count);
	append_fmt(buf, cap, &pos, ",\"multicast_vlan_ids\":");
	append_u16_array(buf, cap, &pos, agent->prov.multicast_vlan_ids,
			 agent->prov.multicast_vlan_id_count);
	append_fmt(buf, cap, &pos, ",\"igmp_upstream_vlan_ids\":");
	append_u16_array(buf, cap, &pos, agent->prov.igmp_upstream_vlan_ids,
			 agent->prov.igmp_upstream_vlan_id_count);
	append_fmt(buf, cap, &pos, ",\"igmp_upstream_tag_controls\":");
	append_u8_array(buf, cap, &pos, agent->prov.igmp_upstream_tag_controls,
			agent->prov.igmp_upstream_tag_control_count);
	append_fmt(buf, cap, &pos, ",\"enhanced_security\":%s,\"broadcast_key_indexes\":",
		   agent->prov.enhanced_security ? "true" : "false");
	append_u8_array(buf, cap, &pos, agent->prov.broadcast_key_indexes,
			agent->prov.broadcast_key_index_count);
	append_fmt(buf, cap, &pos,
		   ",\"data_path_candidate_count\":%zu,\"data_path_all_vlans\":%s,\"backend_state\":",
		   agent->prov.data_paths.count,
		   (dp_active && omci_backend_all_vlans(&agent->backend)) ? "true" : "false");
	append_json_str(buf, cap, &pos, be_state);
	append_fmt(buf, cap, &pos, ",\"active_alloc_id\":");
	if (dp_active && agent->backend.has_active_alloc_id)
		append_fmt(buf, cap, &pos, "%u", agent->backend.active_alloc_id);
	else
		append_fmt(buf, cap, &pos, "null");
	append_fmt(buf, cap, &pos, ",\"active_gem_id\":");
	if (dp_active && agent->backend.has_active_gem_id)
		append_fmt(buf, cap, &pos, "%u", agent->backend.active_gem_id);
	else
		append_fmt(buf, cap, &pos, "null");
	append_fmt(buf, cap, &pos, ",\"backend_error\":");
	if (agent->backend.has_error)
		append_json_str(buf, cap, &pos, agent->backend.error);
	else
		append_fmt(buf, cap, &pos, "null");
	append_fmt(buf, cap, &pos, ",\"event_sequence\":%llu,\"last_transaction\":",
		   (unsigned long long)(agent->events.next_seq > 1u
					? agent->events.next_seq - 1u
					: 0u));
	if (agent->last_tx.valid) {
		append_fmt(buf, cap, &pos,
			   "{\"tci\":%u,\"action\":%u,\"class_id\":%u,\"entity_id\":%u,"
			   "\"attribute_mask\":%u,\"result\":",
			   agent->last_tx.tci, agent->last_tx.action,
			   agent->last_tx.class_id, agent->last_tx.entity_id,
			   agent->last_tx.attribute_mask);
		if (agent->last_tx.has_result)
			append_fmt(buf, cap, &pos, "%u", agent->last_tx.result);
		else
			append_fmt(buf, cap, &pos, "null");
		append_fmt(buf, cap, &pos, "}");
	} else {
		append_fmt(buf, cap, &pos, "null");
	}
	append_fmt(buf, cap, &pos, "}\n");
}

int pon_omci_agent_ipc_handle(void *agent_ptr, const char *cmd_line,
			      char *resp_buf, size_t resp_cap)
{
	const pon_omci_agent_t *agent = agent_ptr;
	char cmd[32], ver[16], arg[32];
	int nf;

	if (!agent || !cmd_line || !resp_buf || resp_cap == 0u)
		return -EINVAL;
	resp_buf[0] = '\0';
	nf = sscanf(cmd_line, "%31s %15s %31s", cmd, ver, arg);
	if (nf == 2 && strcmp(cmd, "STATUS") == 0 && strcmp(ver, "1") == 0) {
		format_status_json(agent, resp_buf, resp_cap);
		return 0;
	}
	if (nf == 2 && strcmp(cmd, "DATAPATH") == 0 && strcmp(ver, "1") == 0)
		return omci_prov_format_datapath_json(&agent->mib, &agent->prov,
						      &agent->backend, resp_buf, resp_cap);
	if (nf == 3 && strcmp(cmd, "EVENTS") == 0 && strcmp(ver, "1") == 0) {
		char *end = NULL;
		unsigned long long after = strtoull(arg, &end, 10);

		if (!end || *end != '\0') {
			snprintf(resp_buf, resp_cap,
				 "{\"error\":\"invalid event cursor\",\"protocol_version\":1}\n");
			return 0;
		}
		(void)pon_event_log_format(&agent->events, (uint64_t)after, resp_buf, resp_cap);
		return 0;
	}
	snprintf(resp_buf, resp_cap,
		 "{\"error\":\"unsupported control request\",\"protocol_version\":1}\n");
	return 0;
}

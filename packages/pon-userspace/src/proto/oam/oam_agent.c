/* SPDX-License-Identifier: GPL-2.0-only */
#include "oam_internal.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pon/proto.h"

struct pon_oam_agent {
	char ctrl_ifname[32];
	uint8_t source_mac[6];
	pon_oam_config_t cfg;
	bool loid_configured;
	const pon_hal_ops_t *hal;
	pon_hal_ctx_t *hal_ctx;
	bool published_service_ready;

	oam_ieee_session_t ieee;
	oam_ctc_session_t ctc;
	pon_event_log_t events;

	bool ieee_operational;
	uint64_t rx_messages;
	uint64_t tx_messages;
	uint64_t parse_errors;
	uint64_t information_rx;
	uint64_t event_rx;
	uint64_t organization_rx;
	bool has_last_code;
	uint8_t last_code;
};

static void publish_service_ready(const pon_oam_agent_t *agent, bool ready)
{
	if (agent->hal && agent->hal->set_service_ready && agent->hal_ctx)
		(void)agent->hal->set_service_ready(agent->hal_ctx, ready);
}

pon_oam_agent_t *pon_oam_agent_create(const char *ctrl_ifname,
				      const uint8_t source_mac[6],
				      const pon_oam_config_t *cfg,
				      const pon_hal_ops_t *hal,
				      pon_hal_ctx_t *hal_ctx)
{
	pon_oam_agent_t *agent;

	if (!source_mac || !cfg)
		return NULL;
	agent = calloc(1u, sizeof(*agent));
	if (!agent)
		return NULL;

	snprintf(agent->ctrl_ifname, sizeof(agent->ctrl_ifname), "%s",
		 ctrl_ifname ? ctrl_ifname : "");
	memcpy(agent->source_mac, source_mac, 6u);
	agent->cfg = *cfg;
	agent->loid_configured = (cfg->loid_len > 0u);
	agent->hal = hal;
	agent->hal_ctx = hal_ctx;
	if (hal && hal->read_hw_identity && hal_ctx) {
		pon_hw_identity_t hw;

		memset(&hw, 0, sizeof(hw));
		if (hal->read_hw_identity(hal_ctx, &hw) == 0 && hw.has_active_serial) {
			agent->cfg.has_active_serial = true;
			memcpy(agent->cfg.active_serial, hw.active_serial, 8u);
		}
	}

	oam_ieee_init(&agent->ieee);
	oam_ctc_init(&agent->ctc);
	pon_event_log_init(&agent->events);
	publish_service_ready(agent, false);
	agent->published_service_ready = false;
	pon_event_log_push(&agent->events, "lifecycle", "OAM agent started");
	return agent;
}

void pon_oam_agent_destroy(pon_oam_agent_t *agent)
{
	free(agent);
}

void pon_oam_agent_on_line_down(pon_oam_agent_t *agent)
{
	if (!agent)
		return;
	pon_event_log_push(&agent->events, "line", "PON control netdev is down");
}

int pon_oam_agent_handle_frame(pon_oam_agent_t *agent,
			       const uint8_t *rx_buf,
			       size_t rx_len,
			       uint8_t *tx_buf,
			       size_t tx_cap,
			       size_t *tx_len)
{
	oam_pdu_t pdu;
	const char *err = NULL;
	uint8_t resp_payload[OAM_MAX_PAYLOAD_LEN];
	size_t resp_payload_len = 0u;
	bool has_resp = false;
	bool current_service_ready;

	if (!agent || (!rx_buf && rx_len > 0u))
		return -EINVAL;
	if (tx_len)
		*tx_len = 0u;

	if (oam_pdu_parse(rx_buf, rx_len, &pdu, &err) != 0) {
		agent->parse_errors++;
		pon_event_log_push(&agent->events, "parse-error", "%s",
				   err ? err : "OAMPDU parse error");
		return 0;
	}

	agent->rx_messages++;
	agent->has_last_code = true;
	agent->last_code = pdu.code;
	if (pdu.code == OAM_CODE_INFORMATION)
		agent->information_rx++;
	else if (pdu.code == OAM_CODE_EVENT_NOTIFICATION)
		agent->event_rx++;
	else if (pdu.code == OAM_CODE_ORGANIZATION_SPECIFIC)
		agent->organization_rx++;

	if (pdu.code == OAM_CODE_INFORMATION) {
		if (oam_ieee_handle_information(&agent->ieee, pdu.payload, pdu.payload_len,
						agent->source_mac, &agent->cfg, &agent->ctc,
						resp_payload, sizeof(resp_payload),
						&resp_payload_len, &err) == 0) {
			if (!agent->ieee_operational) {
				agent->ieee_operational = true;
				pon_event_log_push(&agent->events, "ieee-oam",
						   "IEEE OAM discovery completed");
			}
			has_resp = true;
		} else {
			agent->parse_errors++;
			pon_event_log_push(&agent->events, "parse-error", "%s",
					   err ? err : "information PDU error");
		}
	} else if (pdu.code == OAM_CODE_EVENT_NOTIFICATION) {
		agent->ieee.event_rx++;
		pon_event_log_push(&agent->events, "link-event",
				   "OAM event notification received");
	} else if (pdu.code == OAM_CODE_ORGANIZATION_SPECIFIC && oam_ctc_enabled(&agent->cfg)) {
		oam_ctc_outcome_t outcome;
		size_t i;

		if (oam_ctc_handle_org_pdu(&agent->ctc, pdu.payload, pdu.payload_len,
					   &agent->cfg, agent->source_mac,
					   &outcome, &err) == 0) {
			for (i = 0u; i < outcome.event_count; i++)
				pon_event_log_push(&agent->events, "ctc", "%s", outcome.events[i]);
			if (outcome.has_response) {
				memcpy(resp_payload, outcome.response, outcome.response_len);
				resp_payload_len = outcome.response_len;
				has_resp = true;
			}
		} else {
			agent->parse_errors++;
			pon_event_log_push(&agent->events, "parse-error", "%s",
					   err ? err : "CTC organization PDU error");
		}
	} else if (pdu.code == OAM_CODE_VARIABLE_REQUEST) {
		pon_event_log_push(&agent->events, "unsupported",
				   "IEEE Variable Request received while capability is disabled");
	} else if (pdu.code == OAM_CODE_LOOPBACK_CONTROL) {
		pon_event_log_push(&agent->events, "unsupported",
				   "IEEE remote loopback request received while capability is disabled");
	} else {
		pon_event_log_push(&agent->events, "unsupported",
				   "OAM code 0x%02x ignored", pdu.code);
	}

	current_service_ready =
		(strcmp(agent->ctc.authentication, "accepted") == 0) ||
		(agent->cfg.force_service_ready && agent->ctc.state == OAM_CTC_OPERATIONAL);
	if (current_service_ready != agent->published_service_ready) {
		publish_service_ready(agent, current_service_ready);
		agent->published_service_ready = current_service_ready;
	}

	if (has_resp) {
		int rc;

		if (!tx_buf)
			return -ENOBUFS;
		rc = oam_pdu_build(agent->source_mac, OAM_FLAGS_STABLE, pdu.code,
				   resp_payload, resp_payload_len, tx_buf, tx_cap, tx_len);
		if (rc != 0)
			return rc;
		agent->tx_messages++;
	}
	return 0;
}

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

static void format_status_json(const pon_oam_agent_t *agent, char *buf, size_t cap)
{
	int carrier = read_carrier(agent->ctrl_ifname);
	const char *carrier_str = (carrier == 1) ? "true" : (carrier == 0 ? "false" : "null");
	bool has_obj = false, has_mode = false;
	uint32_t last_obj = 0u;
	uint8_t last_mode = 0u;
	uint16_t vlan_ids[OAM_CTC_MAX_VLAN_IDS];
	size_t vlan_id_count = 0u;
	size_t pos = 0u;
	size_t i;

	oam_ctc_collect_vlan_ids(&agent->ctc, &has_obj, &last_obj, &has_mode, &last_mode,
				 vlan_ids, &vlan_id_count, OAM_CTC_MAX_VLAN_IDS);

	buf[0] = '\0';
	append_fmt(buf, cap, &pos, "{\"protocol_version\":1,\"interface\":");
	append_json_str(buf, cap, &pos, agent->ctrl_ifname);
	append_fmt(buf, cap, &pos, ",\"channel_available\":%s,\"operator\":", carrier_str);
	append_json_str(buf, cap, &pos, agent->cfg.operator_mode);
	append_fmt(buf, cap, &pos,
		   ",\"ieee_discovery_completed\":%s,\"loid_configured\":%s,"
		   "\"rx_messages\":%llu,\"tx_messages\":%llu,\"parse_errors\":%llu,"
		   "\"information_rx\":%llu,\"event_rx\":%llu,\"organization_rx\":%llu,"
		   "\"last_code\":",
		   agent->ieee_operational ? "true" : "false",
		   agent->loid_configured ? "true" : "false",
		   (unsigned long long)agent->rx_messages,
		   (unsigned long long)agent->tx_messages,
		   (unsigned long long)agent->parse_errors,
		   (unsigned long long)agent->information_rx,
		   (unsigned long long)agent->event_rx,
		   (unsigned long long)agent->organization_rx);
	if (agent->has_last_code)
		append_fmt(buf, cap, &pos, "%u", agent->last_code);
	else
		append_fmt(buf, cap, &pos, "null");
	append_fmt(buf, cap, &pos, ",\"ctc_discovery_state\":");
	append_json_str(buf, cap, &pos, oam_ctc_state_name(agent->ctc.state));
	append_fmt(buf, cap, &pos, ",\"ctc_version\":");
	if (agent->ctc.has_selected_version)
		append_fmt(buf, cap, &pos, "%u", agent->ctc.selected_version);
	else
		append_fmt(buf, cap, &pos, "null");
	append_fmt(buf, cap, &pos, ",\"authentication_status\":");
	append_json_str(buf, cap, &pos, agent->ctc.authentication);
	append_fmt(buf, cap, &pos, ",\"authentication_failure\":");
	if (agent->ctc.has_auth_failure)
		append_fmt(buf, cap, &pos, "%u", agent->ctc.auth_failure);
	else
		append_fmt(buf, cap, &pos, "null");
	append_fmt(buf, cap, &pos,
		   ",\"ctc_get_requests\":%llu,\"ctc_set_requests\":%llu,"
		   "\"ctc_unsupported_requests\":%llu,\"vlan_object\":",
		   (unsigned long long)agent->ctc.get_requests,
		   (unsigned long long)agent->ctc.set_requests,
		   (unsigned long long)agent->ctc.unsupported_requests);
	if (has_obj)
		append_fmt(buf, cap, &pos, "%u", last_obj);
	else
		append_fmt(buf, cap, &pos, "null");
	append_fmt(buf, cap, &pos, ",\"vlan_mode\":");
	if (has_mode)
		append_fmt(buf, cap, &pos, "%u", last_mode);
	else
		append_fmt(buf, cap, &pos, "null");
	append_fmt(buf, cap, &pos, ",\"vlan_ids\":[");
	for (i = 0u; i < vlan_id_count; i++)
		append_fmt(buf, cap, &pos, "%s%u", (i == 0u) ? "" : ",", vlan_ids[i]);
	append_fmt(buf, cap, &pos, "],\"event_sequence\":%llu}\n",
		   (unsigned long long)(agent->events.next_seq > 1u
					? agent->events.next_seq - 1u
					: 0u));
}

static void format_datapath_json(const pon_oam_agent_t *agent, char *buf, size_t cap)
{
	bool has_obj = false, has_mode = false;
	uint32_t last_obj = 0u;
	uint8_t last_mode = 0u;
	uint16_t vlan_ids[OAM_CTC_MAX_VLAN_IDS];
	size_t vlan_id_count = 0u;
	size_t pos = 0u;
	size_t i;

	oam_ctc_collect_vlan_ids(&agent->ctc, &has_obj, &last_obj, &has_mode, &last_mode,
				 vlan_ids, &vlan_id_count, OAM_CTC_MAX_VLAN_IDS);

	buf[0] = '\0';
	append_fmt(buf, cap, &pos, "{\"protocol_version\":1,\"operator\":");
	append_json_str(buf, cap, &pos, agent->cfg.operator_mode);
	append_fmt(buf, cap, &pos, ",\"service_ready\":%s,\"vlan_object\":",
		   agent->published_service_ready ? "true" : "false");
	if (has_obj)
		append_fmt(buf, cap, &pos, "%u", last_obj);
	else
		append_fmt(buf, cap, &pos, "null");
	append_fmt(buf, cap, &pos, ",\"vlan_mode\":");
	if (has_mode)
		append_fmt(buf, cap, &pos, "%u", last_mode);
	else
		append_fmt(buf, cap, &pos, "null");
	append_fmt(buf, cap, &pos, ",\"vlan_ids\":[");
	for (i = 0u; i < vlan_id_count; i++)
		append_fmt(buf, cap, &pos, "%s%u", (i == 0u) ? "" : ",", vlan_ids[i]);
	append_fmt(buf, cap, &pos, "]}\n");
}

int pon_oam_agent_ipc_handle(void *agent_ptr, const char *cmd_line,
			     char *resp_buf, size_t resp_cap)
{
	const pon_oam_agent_t *agent = agent_ptr;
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
	if (nf == 2 && strcmp(cmd, "DATAPATH") == 0 && strcmp(ver, "1") == 0) {
		format_datapath_json(agent, resp_buf, resp_cap);
		return 0;
	}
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

/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PON_OAM_INTERNAL_H
#define PON_OAM_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pon/config.h"
#include "pon/hal.h"
#include "pon/ipc.h"

#define OAM_CODE_INFORMATION           0x00u
#define OAM_CODE_EVENT_NOTIFICATION    0x01u
#define OAM_CODE_VARIABLE_REQUEST      0x02u
#define OAM_CODE_LOOPBACK_CONTROL      0x04u
#define OAM_CODE_ORGANIZATION_SPECIFIC 0xfeu

#define OAM_FLAGS_STABLE               0x0050u
#define OAM_ETHER_TYPE_SLOW_PROTOCOLS  0x8809u
#define OAM_SUBTYPE                    0x03u
#define OAM_HEADER_LEN                 18u
#define OAM_MIN_ETH_FRAME_LEN          60u
#define OAM_MAX_PAYLOAD_LEN            1500u

#define OAM_CTC_MAX_VLAN_OBJECTS       32u
#define OAM_CTC_MAX_VLAN_RAW           128u
#define OAM_CTC_MAX_VLAN_IDS           128u
#define OAM_MAX_EVENTS                 16u
#define OAM_MAX_EVENT_MSG              224u

typedef struct {
	uint8_t code;
	const uint8_t *payload;
	size_t payload_len;
} oam_pdu_t;

typedef enum {
	OAM_CTC_PASSIVE_WAIT = 0,
	OAM_CTC_OFFERED = 1,
	OAM_CTC_OPERATIONAL = 2,
} oam_ctc_state_t;

typedef struct {
	bool in_use;
	uint32_t object_index;
	uint8_t mode;
	uint8_t raw[OAM_CTC_MAX_VLAN_RAW];
	size_t raw_len;
} oam_ctc_vlan_t;

typedef struct {
	oam_ctc_state_t state;
	bool has_selected_version;
	uint8_t selected_version;
	const char *authentication;
	bool has_auth_failure;
	uint8_t auth_failure;
	uint64_t get_requests;
	uint64_t set_requests;
	uint64_t unsupported_requests;
	oam_ctc_vlan_t vlans[OAM_CTC_MAX_VLAN_OBJECTS];
	size_t vlan_count;
	bool has_vlan_last;
	uint32_t vlan_last;
} oam_ctc_session_t;

typedef struct {
	bool has_response;
	uint8_t response[OAM_MAX_PAYLOAD_LEN];
	size_t response_len;
	char events[OAM_MAX_EVENTS][OAM_MAX_EVENT_MSG];
	size_t event_count;
} oam_ctc_outcome_t;

typedef struct {
	uint16_t revision;
	uint64_t information_rx;
	uint64_t event_rx;
} oam_ieee_session_t;

/* oam_pdu.c */
int oam_pdu_parse(const uint8_t *frame, size_t len, oam_pdu_t *out,
		  const char **err_out);
int oam_pdu_build(const uint8_t source_mac[6], uint16_t flags, uint8_t code,
		  const uint8_t *payload, size_t payload_len,
		  uint8_t *out, size_t out_cap, size_t *out_len);

/* oam_ieee.c */
void oam_ieee_init(oam_ieee_session_t *sess);
int oam_ieee_handle_information(oam_ieee_session_t *sess,
				const uint8_t *payload, size_t payload_len,
				const uint8_t source_mac[6],
				const pon_oam_config_t *cfg,
				oam_ctc_session_t *ctc,
				uint8_t *out, size_t out_cap, size_t *out_len,
				const char **err_out);

/* oam_ctc.c */
bool oam_ctc_enabled(const pon_oam_config_t *cfg);
void oam_ctc_init(oam_ctc_session_t *ctc);
const char *oam_ctc_state_name(oam_ctc_state_t state);
int oam_ctc_handle_info_tlv(oam_ctc_session_t *ctc,
			    const uint8_t *tlv, size_t tlv_len,
			    const pon_oam_config_t *cfg,
			    uint8_t *out, size_t out_cap, size_t *out_len,
			    const char **err_out);
int oam_ctc_handle_org_pdu(oam_ctc_session_t *ctc,
			   const uint8_t *payload, size_t payload_len,
			   const pon_oam_config_t *cfg,
			   const uint8_t source_mac[6],
			   oam_ctc_outcome_t *outcome,
			   const char **err_out);
void oam_ctc_collect_vlan_ids(const oam_ctc_session_t *ctc,
			      bool *has_last_obj, uint32_t *last_obj,
			      bool *has_last_mode, uint8_t *last_mode,
			      uint16_t *ids, size_t *id_count, size_t id_cap);

#endif

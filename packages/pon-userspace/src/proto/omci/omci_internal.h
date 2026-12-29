/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PON_OMCI_INTERNAL_H
#define PON_OMCI_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pon/config.h"
#include "pon/datapath.h"
#include "pon/hal.h"
#include "pon/ipc.h"

#define OMCI_BASELINE_LEN                 44u
#define OMCI_BASELINE_WITH_MIC_LEN        48u
#define OMCI_EXTENDED_HEADER_LEN          10u
#define OMCI_EXTENDED_MAX_PDU_LEN         1980u
#define OMCI_DEVICE_ID_BASELINE           0x0au
#define OMCI_DEVICE_ID_EXTENDED           0x0bu
#define OMCI_BASELINE_VALUE_CAPACITY      29u
#define OMCI_BASELINE_UPLOAD_CAPACITY     26u
#define OMCI_EXTENDED_GET_VALUE_CAPACITY  (OMCI_EXTENDED_MAX_PDU_LEN - OMCI_EXTENDED_HEADER_LEN - 7u)
#define OMCI_EXTENDED_GET_NEXT_CAPACITY   (OMCI_EXTENDED_MAX_PDU_LEN - OMCI_EXTENDED_HEADER_LEN - 3u)
#define OMCI_AVC_MAX_VALUE_LEN            30u

#define OMCI_RESULT_SUCCESS               0x00u
#define OMCI_RESULT_COMMAND_NOT_SUPPORTED 0x02u
#define OMCI_RESULT_PARAMETER_ERROR       0x03u
#define OMCI_RESULT_UNKNOWN_ME            0x04u
#define OMCI_RESULT_UNKNOWN_INSTANCE      0x05u
#define OMCI_RESULT_INSTANCE_EXISTS       0x07u
#define OMCI_RESULT_ATTRIBUTE_FAILED      0x09u

#define OMCI_ACTION_CREATE                0x04u
#define OMCI_ACTION_DELETE                0x06u
#define OMCI_ACTION_SET                   0x08u
#define OMCI_ACTION_GET                   0x09u
#define OMCI_ACTION_GET_ALL_ALARMS        0x0bu
#define OMCI_ACTION_GET_ALL_ALARMS_NEXT   0x0cu
#define OMCI_ACTION_MIB_UPLOAD            0x0du
#define OMCI_ACTION_MIB_UPLOAD_NEXT       0x0eu
#define OMCI_ACTION_MIB_RESET             0x0fu
#define OMCI_ACTION_AVC                   0x11u
#define OMCI_ACTION_SYNCHRONIZE_TIME      0x18u
#define OMCI_ACTION_GET_NEXT              0x1au
#define OMCI_ACTION_GET_CURRENT_DATA      0x1cu
#define OMCI_ACTION_SET_TABLE             0x1du

#define OMCI_CLASS_ONU_DATA                           2u
#define OMCI_CLASS_CARDHOLDER                         5u
#define OMCI_CLASS_CIRCUIT_PACK                       6u
#define OMCI_CLASS_SOFTWARE_IMAGE                     7u
#define OMCI_CLASS_PPTP_ETHERNET_UNI                  11u
#define OMCI_CLASS_ETHERNET_PM_HISTORY_DATA           24u
#define OMCI_CLASS_MAC_BRIDGE_SERVICE_PROFILE         45u
#define OMCI_CLASS_MAC_BRIDGE_PORT_CONFIG_DATA        47u
#define OMCI_CLASS_MAC_BRIDGE_PORT_PM_HISTORY_DATA    52u
#define OMCI_CLASS_MAC_BRIDGE_PORT_FILTER_PREASSIGN   79u
#define OMCI_CLASS_VLAN_TAGGING_FILTER                84u
#define OMCI_CLASS_ETHERNET_PM_HISTORY_DATA_2         89u
#define OMCI_CLASS_IEEE_8021P_MAPPER                  130u
#define OMCI_CLASS_OLT_G                              131u
#define OMCI_CLASS_ONU_POWER_SHEDDING                 133u
#define OMCI_CLASS_EXTENDED_VLAN_TAGGING              171u
#define OMCI_CLASS_VENDOR_247                         247u
#define OMCI_CLASS_ONU_G                              256u
#define OMCI_CLASS_ONU2_G                             257u
#define OMCI_CLASS_TCONT                              262u
#define OMCI_CLASS_ANI_G                              263u
#define OMCI_CLASS_UNI_G                              264u
#define OMCI_CLASS_GEM_INTERWORKING_TP                266u
#define OMCI_CLASS_GEM_PORT_PM_HISTORY_DATA           267u
#define OMCI_CLASS_GEM_PORT_NETWORK_CTP               268u
#define OMCI_CLASS_GAL_ETHERNET_PROFILE               272u
#define OMCI_CLASS_THRESHOLD_DATA_1                   273u
#define OMCI_CLASS_THRESHOLD_DATA_2                   274u
#define OMCI_CLASS_PRIORITY_QUEUE                     277u
#define OMCI_CLASS_TRAFFIC_SCHEDULER                  278u
#define OMCI_CLASS_TRAFFIC_DESCRIPTOR                 280u
#define OMCI_CLASS_MULTICAST_GEM_INTERWORKING_TP      281u
#define OMCI_CLASS_OMCI                               287u
#define OMCI_CLASS_ETHERNET_PM_HISTORY_DATA_3         296u
#define OMCI_CLASS_MULTICAST_OPERATIONS_PROFILE       309u
#define OMCI_CLASS_MULTICAST_SUBSCRIBER_CONFIG        310u
#define OMCI_CLASS_MULTICAST_SUBSCRIBER_MONITOR       311u
#define OMCI_CLASS_FEC_PM_HISTORY_DATA                312u
#define OMCI_CLASS_VEIP                               329u
#define OMCI_CLASS_ENHANCED_SECURITY_CONTROL          332u
#define OMCI_CLASS_ETHERNET_FRAME_EXTENDED_PM         334u
#define OMCI_CLASS_VENDOR_351                         351u
#define OMCI_CLASS_VENDOR_65330                       0xff32u
#define OMCI_CLASS_VENDOR_65346                       0xff42u
#define OMCI_CLASS_CUC_ONU_CAPABILITY                 0xffb1u
#define OMCI_CLASS_ONU_CAPABILITY                     0xfff9u
#define OMCI_CLASS_CTC_LOID_AUTH                      0xfffau

#define OMCI_MAX_ATTRS            16u
#define OMCI_MAX_SCALAR_LEN       64u
#define OMCI_MAX_TABLE_KEY_LEN    8u
#define OMCI_MAX_TABLE_ROW_LEN    24u
#define OMCI_MAX_TABLE_ROWS       256u
#define OMCI_MAX_ENTITIES         512u
#define OMCI_MAX_UPLOAD_RECORDS   2048u
#define OMCI_MAX_AVCS             8u
#define OMCI_CACHE_SIZE           32u
#define OMCI_MAX_VLANS            64u
#define OMCI_MAX_BCAST_KEYS       16u
#define OMCI_MAX_CHALLENGES       16u

typedef enum {
    OMCI_ENC_BASELINE = 0,
    OMCI_ENC_EXTENDED = 1,
} omci_encoding_t;

typedef struct {
    omci_encoding_t encoding;
    uint16_t tci;
    uint8_t message_type;
    uint8_t action;
    uint16_t class_id;
    uint16_t entity_id;
    uint16_t attribute_mask;
    const uint8_t *payload;
    size_t payload_len;
    const uint8_t *content;
    size_t content_len;
} omci_request_t;

typedef struct {
    uint8_t data[OMCI_EXTENDED_MAX_PDU_LEN];
    size_t len;
    bool has_result;
    uint8_t result;
} omci_response_t;

typedef enum {
    OMCI_ORIGIN_ONU = 0,
    OMCI_ORIGIN_OLT = 1,
} omci_origin_t;

typedef enum {
    OMCI_ACCESS_RO = 0,
    OMCI_ACCESS_RW = 1,
} omci_access_t;

typedef enum {
    OMCI_ATTR_SCALAR = 0,
    OMCI_ATTR_TABLE = 1,
} omci_attr_kind_t;

typedef enum {
    OMCI_CREATE_NONE = 0,
    OMCI_CREATE_REQUIRED = 1,
    OMCI_CREATE_OPTIONAL = 2,
} omci_create_kind_t;

typedef struct {
    uint8_t index;
    omci_access_t access;
    omci_attr_kind_t kind;
    size_t length; /* scalar byte length or table row length */
    omci_create_kind_t create_kind;
    size_t create_offset;
    const uint8_t *default_val;
    size_t default_len;
    bool upload;
} omci_attr_def_t;

typedef struct {
    uint16_t class_id;
    const char *name;
    omci_origin_t origin;
    uint32_t actions;
    const omci_attr_def_t *attrs;
    size_t attr_count;
} omci_me_def_t;

/* omci_pdu.c */
uint16_t omci_attribute_bit(uint8_t index);
const char *omci_request_selector_name(const omci_request_t *req);
size_t omci_request_get_capacity(const omci_request_t *req);
size_t omci_request_get_next_capacity(const omci_request_t *req);
int omci_request_parse(const uint8_t *frame, size_t len, omci_request_t *out, char *err, size_t err_cap);

int omci_resp_result(const omci_request_t *req, uint8_t result, omci_response_t *out);
int omci_resp_get_success(const omci_request_t *req, uint16_t returned_mask,
                          const uint8_t *values, size_t values_len, omci_response_t *out);
int omci_resp_get_next_success(const omci_request_t *req, uint16_t returned_mask,
                               const uint8_t *values, size_t values_len, omci_response_t *out);
int omci_resp_mib_upload(const omci_request_t *req, uint16_t command_count, omci_response_t *out);
int omci_resp_mib_upload_next(const omci_request_t *req, uint16_t class_id, uint16_t entity_id,
                              uint16_t attribute_mask, const uint8_t *values, size_t values_len,
                              omci_response_t *out);
int omci_resp_get_all_alarms(const omci_request_t *req, uint16_t count, omci_response_t *out);
int omci_resp_get_all_alarms_next_empty(const omci_request_t *req, omci_response_t *out);
int omci_resp_sync_time_success(const omci_request_t *req, omci_response_t *out);
int omci_resp_avc(uint16_t tci, uint16_t class_id, uint16_t entity_id,
                  uint16_t attribute_mask, const uint8_t *values, size_t values_len,
                  uint8_t out[OMCI_BASELINE_LEN]);

/* omci_schema.c */
const omci_me_def_t *omci_schema_table(size_t *out_count);
const omci_me_def_t *omci_schema_find(uint16_t class_id);
bool omci_schema_supports_action(const omci_me_def_t *def, uint8_t action);

/* omci_sec.c */
void omci_sec_onu_challenge(const uint8_t olt_challenge[16],
                            const uint8_t random_bytes[16],
                            uint8_t out_challenge[16]);
int omci_sec_auth_result(const uint8_t olt_challenges[][16],
                         const uint8_t onu_challenges[][16],
                         size_t count,
                         const uint8_t identity[8],
                         bool olt_first,
                         uint8_t out[16]);
int omci_sec_msk(const uint8_t olt_challenges[][16],
                 const uint8_t onu_challenges[][16],
                 size_t count,
                 uint8_t out[16]);
int omci_sec_msk_name(const uint8_t olt_challenges[][16],
                      const uint8_t onu_challenges[][16],
                      size_t count,
                      uint8_t out[16]);

/* omci_mib.c */
typedef struct {
    uint8_t key[OMCI_MAX_TABLE_KEY_LEN];
    uint8_t key_len;
    uint8_t val[OMCI_MAX_TABLE_ROW_LEN];
    uint8_t val_len;
} omci_table_row_t;

typedef struct {
    bool present;
    uint8_t index;
    bool writable;
    bool is_table;
    bool upload;
    size_t len; /* scalar length or table row length */
    uint8_t value[OMCI_MAX_SCALAR_LEN];
    omci_table_row_t *rows;
    size_t row_count;
    size_t row_cap;
} omci_attr_t;

typedef struct {
    bool in_use;
    bool olt_created;
    uint16_t class_id;
    uint16_t entity_id;
    omci_attr_t attrs[OMCI_MAX_ATTRS];
} omci_entity_t;

typedef struct {
    uint16_t class_id;
    uint16_t entity_id;
    uint16_t attribute_mask;
    uint8_t values[OMCI_BASELINE_UPLOAD_CAPACITY];
    size_t values_len;
} omci_upload_record_t;

typedef struct {
    uint16_t class_id;
    uint16_t entity_id;
    uint16_t attribute_mask;
    uint8_t value[OMCI_AVC_MAX_VALUE_LEN];
    size_t value_len;
} omci_avc_t;

typedef struct {
    bool valid;
    uint16_t class_id;
    uint16_t entity_id;
    uint16_t attribute_mask;
    uint8_t *bytes;
    size_t len;
} omci_table_snapshot_t;

typedef struct {
    pon_omci_config_t cfg;
    uint8_t onu_serial[8];
    bool enhanced_security;
    omci_entity_t *entities; /* OMCI_MAX_ENTITIES entries */
    size_t entity_count;
    omci_table_snapshot_t table_snapshot;
    omci_upload_record_t *upload_records;
    size_t upload_count;
    size_t upload_cap;
    bool has_pending_msk;
    uint8_t pending_msk[16];
    omci_avc_t avcs[OMCI_MAX_AVCS];
    size_t avc_count;
} omci_mib_t;

int omci_mib_init(omci_mib_t *mib, const pon_omci_config_t *cfg);
void omci_mib_destroy(omci_mib_t *mib);
void omci_mib_set_onu_serial(omci_mib_t *mib, const uint8_t serial[8]);
int omci_mib_dispatch(omci_mib_t *mib, const omci_request_t *req, omci_response_t *resp);
bool omci_mib_take_pending_msk(omci_mib_t *mib, uint8_t out_msk[16]);
void omci_mib_complete_msk_install(omci_mib_t *mib, bool installed);
size_t omci_mib_take_avcs(omci_mib_t *mib, omci_avc_t out[OMCI_MAX_AVCS]);
const omci_entity_t *omci_mib_find_const(const omci_mib_t *mib, uint16_t class_id, uint16_t entity_id);

/* omci_prov.c */
typedef struct {
    char olt_vendor_id[16];
    char olt_equipment_id[32];
    char olt_version[32];
    size_t configured_tconts;
    size_t gem_ports;
    size_t gem_interworking_tps;
    size_t vlan_rules;
    uint16_t vlan_ids[OMCI_MAX_VLANS];
    size_t vlan_id_count;
    uint16_t multicast_vlan_ids[OMCI_MAX_VLANS];
    size_t multicast_vlan_id_count;
    uint16_t igmp_upstream_vlan_ids[OMCI_MAX_VLANS];
    size_t igmp_upstream_vlan_id_count;
    uint8_t igmp_upstream_tag_controls[4];
    size_t igmp_upstream_tag_control_count;
    bool enhanced_security;
    uint8_t broadcast_key_indexes[OMCI_MAX_BCAST_KEYS];
    size_t broadcast_key_index_count;
    pon_datapath_spec_t data_paths;
} omci_prov_snapshot_t;

typedef struct {
    const pon_hal_ops_t *hal;
    pon_hal_ctx_t *hal_ctx;
    uint32_t alloc_id_timeout_s;
    bool waiting;
    uint64_t waiting_since_ms;
    pon_datapath_spec_t applied;
    const char *state;
    bool has_active_alloc_id;
    uint16_t active_alloc_id;
    bool has_active_gem_id;
    uint16_t active_gem_id;
    bool all_vlans;
    bool has_error;
    char error[160];
} omci_backend_t;

void omci_prov_build_snapshot(const omci_mib_t *mib, omci_prov_snapshot_t *out);
void omci_backend_init(omci_backend_t *be, const pon_hal_ops_t *hal,
                       pon_hal_ctx_t *hal_ctx, uint32_t alloc_id_timeout_s);
void omci_backend_reconcile(omci_backend_t *be, const omci_prov_snapshot_t *snap);
int omci_backend_next_timeout_ms(const omci_backend_t *be);
bool omci_backend_all_vlans(const omci_backend_t *be);
int omci_prov_format_datapath_json(const omci_mib_t *mib, const omci_prov_snapshot_t *snap,
                                   const omci_backend_t *be, char *buf, size_t cap);

#endif

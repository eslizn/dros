/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PON_CONFIG_H
#define PON_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "pon/datapath.h"

typedef struct {
    char line_name[32];
    char device[32];
    char driver[32];
    bool mode_set;
    pon_line_mode_t mode;
    char serial_number[64];
    char registration_id[128];
    uint32_t dev_wait_timeout;
} pon_line_config_t;

typedef struct {
    char device[32];
    uint8_t omcc_version;
    bool alcl_hgu;
    bool disable_enhanced_security;
    uint32_t alloc_id_timeout;
    uint8_t vendor_id[32];      size_t vendor_id_len;
    uint8_t equipment_id[32];   size_t equipment_id_len;
    uint8_t hw_version[32];     size_t hw_version_len;
    uint8_t sw_version[32];     size_t sw_version_len;
    uint8_t operator_id[16];    size_t operator_id_len;
    uint8_t loid[32];           size_t loid_len;
    uint8_t loid_password[32];  size_t loid_password_len;
    uint8_t serial_number[32];  size_t serial_number_len;
} pon_omci_config_t;

typedef struct {
    char device[32];
    char operator_mode[16];
    uint8_t ctc_oui[3];
    uint8_t ctc_versions[8];    size_t ctc_versions_len;
    uint8_t vendor_id[32];      size_t vendor_id_len;
    uint8_t model[32];          size_t model_len;
    uint8_t equipment_id[32];   size_t equipment_id_len;
    uint8_t hw_version[32];     size_t hw_version_len;
    uint8_t sw_version[32];     size_t sw_version_len;
    uint8_t fw_version[32];     size_t fw_version_len;
    bool chipset_id_set;
    uint8_t chipset_id[8];
    uint8_t loid[32];           size_t loid_len;
    uint8_t loid_password[32];  size_t loid_password_len;
    uint8_t region_code[32];    size_t region_code_len;
    uint8_t auth_info[10];
    bool identity_block_set;
    uint8_t identity_block[54];
    uint8_t ge_ports;
    bool force_service_ready;
    bool huawei_compat;
    bool has_active_serial;
    uint8_t active_serial[8];
} pon_oam_config_t;

typedef struct {
    pon_line_config_t line;
    pon_omci_config_t omci;
    pon_oam_config_t oam;
} pon_full_config_t;

typedef struct {
    bool has_active_serial;
    uint8_t active_serial[8];
    uint8_t mac_addr[6];
    char dt_model[64];
    uint8_t chipset_id[8];
    char os_version[32];
} pon_hw_identity_t;

int pon_config_load_file(const char *path, const char *line_name, pon_full_config_t *out, char *err, size_t err_cap);
int pon_config_parse_str(const char *ini_text, const char *line_name, pon_full_config_t *out, char *err, size_t err_cap);
void pon_config_resolve_defaults(pon_full_config_t *cfg, const pon_hw_identity_t *hw);
void pon_omci_encode_onu_serial(const pon_omci_config_t *cfg, uint8_t out_sn[8]);
void pon_oam_encode_onu_serial(const pon_oam_config_t *cfg, const uint8_t source_mac[6], uint8_t out_sn[8]);

#endif

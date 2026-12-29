/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PON_HAL_INTERNAL_H
#define PON_HAL_INTERNAL_H

#include "pon/hal.h"

typedef enum {
    PON_SV_TEXT = 0,
    PON_SV_BOOL,
    PON_SV_S32,
    PON_SV_U32,
    PON_SV_U64,
    PON_SV_DOUBLE,
} pon_status_val_kind_t;

typedef struct {
    const char *name;
    pon_status_val_kind_t kind;
    union {
        char text[64];
        bool b;
        int32_t s32;
        uint32_t u32;
        uint64_t u64;
        double f64;
    } v;
} pon_status_field_t;

typedef struct {
    const char *name;
    size_t count;
    pon_status_field_t fields[24];
} pon_status_group_t;

typedef struct {
    pon_status_group_t groups[5];
} pon_status_snapshot_t;

void pon_status_snapshot_init(pon_status_snapshot_t *snap);
void pon_status_add_text(pon_status_group_t *g, const char *name, const char *val);
void pon_status_add_bool(pon_status_group_t *g, const char *name, bool val);
void pon_status_add_s32(pon_status_group_t *g, const char *name, int32_t val);
void pon_status_add_u32(pon_status_group_t *g, const char *name, uint32_t val);
void pon_status_add_u64(pon_status_group_t *g, const char *name, uint64_t val);
void pon_status_convert_optics(pon_status_snapshot_t *snap);
int pon_status_format(const pon_status_snapshot_t *snap, bool as_json, char *buf, size_t cap);

int pon_datapath_parse_text(const char *text, pon_datapath_spec_t *out, bool *configured, uint32_t *pending_count);
int pon_datapath_format_replace(const pon_datapath_spec_t *spec, char *buf, size_t cap);
void pon_read_os_release_version(char *out, size_t cap);
void pon_read_dt_identity(char *model_out, size_t model_cap, uint8_t chipset_id[8]);

extern const pon_hal_ops_t pon_hal_linux_xpon_ops;
extern const pon_hal_ops_t pon_hal_mock_ops;

#endif

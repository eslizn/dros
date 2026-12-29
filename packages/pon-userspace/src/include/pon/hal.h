/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PON_HAL_H
#define PON_HAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "pon/config.h"
#include "pon/datapath.h"

typedef struct pon_hal_ctx pon_hal_ctx_t;

typedef struct {
    const char *name;
    int (*open)(const char *pon_dev, pon_hal_ctx_t **out);
    void (*close)(pon_hal_ctx_t *ctx);
    int (*read_hw_identity)(pon_hal_ctx_t *ctx, pon_hw_identity_t *out);
    int (*get_mode)(pon_hal_ctx_t *ctx, pon_line_mode_t *configured, pon_line_mode_t *active, bool *pending);
    int (*set_mode)(pon_hal_ctx_t *ctx, pon_line_mode_t mode);
    int (*set_identity)(pon_hal_ctx_t *ctx, const char *norm_serial, const char *norm_reg_id);
    int (*get_identity_text)(pon_hal_ctx_t *ctx, char *sn, size_t sn_cap, char *active_sn, size_t act_cap, char *reg, size_t reg_cap);
    int (*read_datapath)(pon_hal_ctx_t *ctx, pon_datapath_spec_t *out, bool *configured, uint32_t *pending_count);
    /* Returns 0 on success, -EAGAIN when waiting for PLOAM Alloc-ID, or negative errno. */
    int (*apply_datapath)(pon_hal_ctx_t *ctx, const pon_datapath_spec_t *spec);
    int (*clear_datapath)(pon_hal_ctx_t *ctx);
    int (*install_omci_msk)(pon_hal_ctx_t *ctx, const uint8_t msk[16]);
    int (*set_service_ready)(pon_hal_ctx_t *ctx, bool ready);
    int (*format_status)(pon_hal_ctx_t *ctx, bool as_json, char *buf, size_t cap);
} pon_hal_ops_t;

const pon_hal_ops_t *pon_hal_select(const char *driver_name, const char *pon_dev);
int pon_normalize_serial(const char *input, char *out, size_t out_cap);
int pon_normalize_registration_id(const char *input, char *out, size_t out_cap);

#endif

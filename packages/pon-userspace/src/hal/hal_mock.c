/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L

#include "pon/buf.h"
#include "pon/hal_internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

struct pon_hal_ctx {
    char pon_dev[32];
    bool use_dir;
    char dir[256];
    /* In-memory fallback state when PON_MOCK_DIR is unset. */
    pon_line_mode_t cfg_mode;
    pon_line_mode_t act_mode;
    char serial_number[32];
    char active_serial_number[32];
    char registration_id[96];
    char data_path_text[2048];
    uint8_t msk[16];
    bool msk_set;
    bool service_ready;
    int force_eagain;
    int32_t temp_8472;
    uint32_t voltage_8472;
    uint32_t tx_bias_8472;
    uint32_t tx_power_8472;
    uint32_t rx_power_8472;
};

static int mock_read_file(const pon_hal_ctx_t *ctx, const char *name, char *buf, size_t cap)
{
    char path[320];
    FILE *fp;
    size_t n;

    snprintf(path, sizeof(path), "%s/%s", ctx->dir, name);
    fp = fopen(path, "r");
    if (!fp)
        return -errno;
    n = fread(buf, 1, cap - 1, fp);
    fclose(fp);
    buf[n] = '\0';
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' ||
                     buf[n - 1] == ' ' || buf[n - 1] == '\t')) {
        buf[--n] = '\0';
    }
    return 0;
}

static int mock_write_file(const pon_hal_ctx_t *ctx, const char *name, const char *val)
{
    char path[320];
    FILE *fp;
    size_t len = strlen(val);

    snprintf(path, sizeof(path), "%s/%s", ctx->dir, name);
    fp = fopen(path, "w");
    if (!fp)
        return -errno;
    if (fwrite(val, 1, len, fp) != len) {
        int e = errno ? errno : EIO;
        fclose(fp);
        return -e;
    }
    fclose(fp);
    return 0;
}

static int mock_open(const char *pon_dev, pon_hal_ctx_t **out)
{
    pon_hal_ctx_t *ctx;
    const char *env_dir;

    if (!out)
        return -EINVAL;
    ctx = calloc(1, sizeof(*ctx));
    if (!ctx)
        return -ENOMEM;

    snprintf(ctx->pon_dev, sizeof(ctx->pon_dev), "%s", (pon_dev && *pon_dev) ? pon_dev : "pon0");
    ctx->cfg_mode = PON_MODE_XGSPON;
    ctx->act_mode = PON_MODE_XGSPON;
    snprintf(ctx->serial_number, sizeof(ctx->serial_number), "none");
    snprintf(ctx->active_serial_number, sizeof(ctx->active_serial_number), "none");
    snprintf(ctx->registration_id, sizeof(ctx->registration_id), "default-zero");
    snprintf(ctx->data_path_text, sizeof(ctx->data_path_text), "configured=0 count=0 pending=0\n");
    ctx->temp_8472 = 10240;     /* 40.00 C */
    ctx->voltage_8472 = 33000;  /* 3.30 V */
    ctx->tx_bias_8472 = 10000;  /* 20.00 mA */
    ctx->tx_power_8472 = 15849; /* ~2.00 dBm */
    ctx->rx_power_8472 = 100;   /* -20.00 dBm */

    env_dir = getenv("PON_MOCK_DIR");
    if (env_dir && *env_dir) {
        struct stat st;
        ctx->use_dir = true;
        snprintf(ctx->dir, sizeof(ctx->dir), "%s", env_dir);
        if (stat(ctx->dir, &st) != 0)
            (void)mkdir(ctx->dir, 0755);
    }

    *out = ctx;
    return 0;
}

static void mock_close(pon_hal_ctx_t *ctx)
{
    free(ctx);
}

static int mock_read_hw_identity(pon_hal_ctx_t *ctx, pon_hw_identity_t *out)
{
    char buf[128];

    if (!ctx || !out)
        return -EINVAL;
    memset(out, 0, sizeof(*out));

    if (ctx->use_dir) {
        if (mock_read_file(ctx, "active_serial_number", buf, sizeof(buf)) == 0 &&
            strlen(buf) == 16 && pon_hex_decode(buf, out->active_serial, 8) == 8) {
            out->has_active_serial = true;
        }
        if (mock_read_file(ctx, "mac_addr", buf, sizeof(buf)) == 0) {
            unsigned int m[6];
            if (sscanf(buf, "%x:%x:%x:%x:%x:%x",
                       &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) == 6) {
                int i;
                for (i = 0; i < 6; i++)
                    out->mac_addr[i] = (uint8_t)m[i];
            }
        }
        (void)mock_read_file(ctx, "dt_model", out->dt_model, sizeof(out->dt_model));
        if (mock_read_file(ctx, "chipset_id", buf, sizeof(buf)) == 0 && strlen(buf) == 16)
            (void)pon_hex_decode(buf, out->chipset_id, 8);
        (void)mock_read_file(ctx, "os_version", out->os_version, sizeof(out->os_version));
    } else {
        if (strlen(ctx->active_serial_number) == 16 &&
            pon_hex_decode(ctx->active_serial_number, out->active_serial, 8) == 8) {
            out->has_active_serial = true;
        }
        out->mac_addr[0] = 0x02;
        out->mac_addr[1] = 0x00;
        out->mac_addr[2] = 0x50;
        out->mac_addr[3] = 0x4F;
        out->mac_addr[4] = 0x4E;
        out->mac_addr[5] = 0x01;
        snprintf(out->dt_model, sizeof(out->dt_model), "DROS Mock ONU");
        snprintf(out->os_version, sizeof(out->os_version), "dros-mock");
    }
    return 0;
}

static int mock_get_mode(pon_hal_ctx_t *ctx, pon_line_mode_t *configured,
                         pon_line_mode_t *active, bool *pending)
{
    pon_line_mode_t cfg_m = ctx->cfg_mode;
    pon_line_mode_t act_m = ctx->act_mode;

    if (!ctx)
        return -EINVAL;
    if (ctx->use_dir) {
        char buf[64];
        if (mock_read_file(ctx, "configured_mode", buf, sizeof(buf)) == 0)
            (void)pon_line_mode_parse(buf, &cfg_m);
        if (mock_read_file(ctx, "active_mode", buf, sizeof(buf)) == 0) {
            if (strcmp(buf, "none") == 0)
                act_m = PON_MODE_UNKNOWN;
            else
                (void)pon_line_mode_parse(buf, &act_m);
        }
    }
    if (configured)
        *configured = cfg_m;
    if (active)
        *active = act_m;
    if (pending)
        *pending = (act_m != PON_MODE_UNKNOWN && act_m != cfg_m);
    return 0;
}

static int mock_set_mode(pon_hal_ctx_t *ctx, pon_line_mode_t mode)
{
    if (!ctx || mode < PON_MODE_GPON || mode > PON_MODE_EPON_10G_10G)
        return -EINVAL;
    ctx->cfg_mode = mode;
    if (ctx->use_dir) {
        char line[64];
        char act_buf[64];
        snprintf(line, sizeof(line), "%s\n", pon_line_mode_name(mode));
        if (mock_write_file(ctx, "configured_mode", line) != 0)
            return -EIO;
        /* Keep pre-existing active_mode to allow pending-mode bounce tests. */
        if (mock_read_file(ctx, "active_mode", act_buf, sizeof(act_buf)) != 0)
            (void)mock_write_file(ctx, "active_mode", line);
    } else {
        ctx->act_mode = mode;
    }
    return 0;
}

static int mock_set_identity(pon_hal_ctx_t *ctx, const char *norm_serial, const char *norm_reg_id)
{
    if (!ctx)
        return -EINVAL;
    if (norm_serial && *norm_serial) {
        const char *val = strcmp(norm_serial, "default") == 0 ? "none" : norm_serial;
        snprintf(ctx->serial_number, sizeof(ctx->serial_number), "%s", val);
        if (ctx->use_dir) {
            char line[128];
            snprintf(line, sizeof(line), "%s\n", val);
            (void)mock_write_file(ctx, "serial_number", line);
        }
    }
    if (norm_reg_id && *norm_reg_id) {
        const char *val = strcmp(norm_reg_id, "default") == 0 ? "default-zero" : norm_reg_id;
        snprintf(ctx->registration_id, sizeof(ctx->registration_id), "%s", val);
        if (ctx->use_dir) {
            char line[128];
            snprintf(line, sizeof(line), "%s\n", val);
            (void)mock_write_file(ctx, "registration_id", line);
        }
    }
    return 0;
}

static int mock_get_identity_text(pon_hal_ctx_t *ctx, char *sn, size_t sn_cap,
                                  char *active_sn, size_t act_cap, char *reg, size_t reg_cap)
{
    if (!ctx)
        return -EINVAL;
    if (sn && sn_cap > 0) {
        if (!ctx->use_dir || mock_read_file(ctx, "serial_number", sn, sn_cap) != 0)
            snprintf(sn, sn_cap, "%s", ctx->serial_number);
    }
    if (active_sn && act_cap > 0) {
        if (!ctx->use_dir || mock_read_file(ctx, "active_serial_number", active_sn, act_cap) != 0)
            snprintf(active_sn, act_cap, "%s", ctx->active_serial_number);
    }
    if (reg && reg_cap > 0) {
        if (!ctx->use_dir || mock_read_file(ctx, "registration_id", reg, reg_cap) != 0)
            snprintf(reg, reg_cap, "%s", ctx->registration_id);
    }
    return 0;
}

static int mock_check_eagain(pon_hal_ctx_t *ctx)
{
    if (ctx->use_dir) {
        char buf[32];
        if (mock_read_file(ctx, "force_eagain", buf, sizeof(buf)) == 0) {
            if (strcmp(buf, "1") == 0)
                return -EAGAIN;
            if (strcmp(buf, "once") == 0) {
                (void)mock_write_file(ctx, "force_eagain", "0\n");
                return -EAGAIN;
            }
        }
    } else if (ctx->force_eagain > 0) {
        ctx->force_eagain--;
        return -EAGAIN;
    }
    return 0;
}

static int mock_read_datapath(pon_hal_ctx_t *ctx, pon_datapath_spec_t *out,
                              bool *configured, uint32_t *pending_count)
{
    char buf[2048];

    if (!ctx)
        return -EINVAL;
    if (!ctx->use_dir || mock_read_file(ctx, "data_path", buf, sizeof(buf)) != 0)
        snprintf(buf, sizeof(buf), "%s", ctx->data_path_text);
    return pon_datapath_parse_text(buf, out, configured, pending_count);
}

static int mock_apply_datapath(pon_hal_ctx_t *ctx, const pon_datapath_spec_t *spec)
{
    char cmd[2048];
    char stored[2048];
    size_t pos;
    size_t i;
    int rc;

    if (!ctx || !spec)
        return -EINVAL;
    rc = mock_check_eagain(ctx);
    if (rc != 0)
        return rc;
    rc = pon_datapath_format_replace(spec, cmd, sizeof(cmd));
    if (rc != 0)
        return rc;

    pos = (size_t)snprintf(stored, sizeof(stored), "configured=%d count=%zu pending=0",
                           spec->count > 0 ? 1 : 0, spec->count);
    for (i = 0; i < spec->count && pos + 32 < sizeof(stored); i++) {
        const pon_datapath_entry_t *e = &spec->entries[i];
        int n = snprintf(stored + pos, sizeof(stored) - pos, " path=%u:%u:%u:%02x:%u",
                         (unsigned int)e->alloc_id,
                         (unsigned int)e->gem_id,
                         (unsigned int)e->vlan_id,
                         (unsigned int)e->pbit_mask,
                         e->multicast ? 1u : 0u);
        if (n > 0)
            pos += (size_t)n;
    }
    if (pos + 2 < sizeof(stored)) {
        stored[pos++] = '\n';
        stored[pos] = '\0';
    }
    snprintf(ctx->data_path_text, sizeof(ctx->data_path_text), "%s", stored);
    if (ctx->use_dir)
        return mock_write_file(ctx, "data_path", stored);
    return 0;
}

static int mock_clear_datapath(pon_hal_ctx_t *ctx)
{
    if (!ctx)
        return -EINVAL;
    snprintf(ctx->data_path_text, sizeof(ctx->data_path_text), "configured=0 count=0 pending=0\n");
    if (ctx->use_dir)
        return mock_write_file(ctx, "data_path", ctx->data_path_text);
    return 0;
}

static int mock_install_omci_msk(pon_hal_ctx_t *ctx, const uint8_t msk[16])
{
    if (!ctx || !msk)
        return -EINVAL;
    memcpy(ctx->msk, msk, 16);
    ctx->msk_set = true;
    if (ctx->use_dir) {
        char hex[34];
        pon_hex_encode(msk, 16, hex);
        hex[32] = '\n';
        hex[33] = '\0';
        return mock_write_file(ctx, "omci_msk", hex);
    }
    return 0;
}

static int mock_set_service_ready(pon_hal_ctx_t *ctx, bool ready)
{
    if (!ctx)
        return -EINVAL;
    ctx->service_ready = ready;
    if (ctx->use_dir)
        return mock_write_file(ctx, "service_ready", ready ? "1\n" : "0\n");
    return 0;
}

static int mock_read_int_override(const pon_hal_ctx_t *ctx, const char *name, int64_t def)
{
    char buf[64];
    char *end = NULL;
    long long v;

    if (!ctx->use_dir || mock_read_file(ctx, name, buf, sizeof(buf)) != 0 || !buf[0])
        return (int)def;
    errno = 0;
    v = strtoll(buf, &end, 10);
    if (errno != 0 || !end || *end != '\0')
        return (int)def;
    return (int)v;
}

static int mock_format_status(pon_hal_ctx_t *ctx, bool as_json, char *buf, size_t cap)
{
    pon_status_snapshot_t snap;
    pon_line_mode_t cfg_m = PON_MODE_UNKNOWN, act_m = PON_MODE_UNKNOWN;
    bool pending = false;
    bool dp_cfg = false;
    bool svc_ready = ctx->service_ready;
    char sn[32] = "";
    char reg[96] = "";
    char rbuf[32];

    if (!ctx || !buf || cap == 0)
        return -EINVAL;
    (void)mock_get_mode(ctx, &cfg_m, &act_m, &pending);
    (void)mock_read_datapath(ctx, NULL, &dp_cfg, NULL);
    (void)mock_get_identity_text(ctx, sn, sizeof(sn), NULL, 0, reg, sizeof(reg));
    if (ctx->use_dir && mock_read_file(ctx, "service_ready", rbuf, sizeof(rbuf)) == 0)
        svc_ready = (strcmp(rbuf, "1") == 0);

    pon_status_snapshot_init(&snap);

    pon_status_add_text(&snap.groups[0], "configured_mode", pon_line_mode_name(cfg_m));
    pon_status_add_text(&snap.groups[0], "active_mode",
                        act_m == PON_MODE_UNKNOWN ? "none" : pon_line_mode_name(act_m));
    pon_status_add_bool(&snap.groups[0], "mode_pending", pending);
    pon_status_add_text(&snap.groups[0], "lifecycle", "mock");
    pon_status_add_s32(&snap.groups[0], "last_start_error", 0);
    pon_status_add_bool(&snap.groups[0], "optical_signal", true);
    pon_status_add_bool(&snap.groups[0], "rx_active", true);
    pon_status_add_bool(&snap.groups[0], "phy_ready", true);
    pon_status_add_text(&snap.groups[0], "xgtc_sync", "synced");
    pon_status_add_bool(&snap.groups[0], "pcs_sync", true);
    pon_status_add_bool(&snap.groups[0], "pcs_profile_valid", true);
    pon_status_add_text(&snap.groups[0], "pcs_profile", pon_line_mode_name(cfg_m));

    pon_status_add_s32(&snap.groups[1], "error", 0);
    pon_status_add_text(&snap.groups[1], "calibration", "mock");
    pon_status_add_bool(&snap.groups[1], "tx_gate_enabled", true);
    pon_status_add_s32(&snap.groups[1], "temperature_8472",
                       (int32_t)mock_read_int_override(ctx, "temperature_8472", ctx->temp_8472));
    pon_status_add_u32(&snap.groups[1], "voltage_8472",
                       (uint32_t)mock_read_int_override(ctx, "voltage_8472", ctx->voltage_8472));
    pon_status_add_u32(&snap.groups[1], "tx_bias_8472",
                       (uint32_t)mock_read_int_override(ctx, "tx_bias_8472", ctx->tx_bias_8472));
    pon_status_add_u32(&snap.groups[1], "tx_power_8472",
                       (uint32_t)mock_read_int_override(ctx, "tx_power_8472", ctx->tx_power_8472));
    pon_status_add_u32(&snap.groups[1], "rx_power_8472",
                       (uint32_t)mock_read_int_override(ctx, "rx_power_8472", ctx->rx_power_8472));

    pon_status_add_text(&snap.groups[2], "onu_state", pon_line_mode_is_epon(cfg_m) ? "epon" : "o5");
    pon_status_add_bool(&snap.groups[2], "onu_id_valid", true);
    pon_status_add_u32(&snap.groups[2], "onu_id", 1);
    pon_status_add_text(&snap.groups[2], "mpcp_state", pon_line_mode_is_epon(cfg_m) ? "registered" : "n/a");
    pon_status_add_bool(&snap.groups[2], "llid_valid", pon_line_mode_is_epon(cfg_m));
    pon_status_add_u32(&snap.groups[2], "llid", pon_line_mode_is_epon(cfg_m) ? 1u : 0u);
    pon_status_add_bool(&snap.groups[2], "upstream_tx_armed", true);
    pon_status_add_bool(&snap.groups[2], "serial_configured", strcmp(sn, "none") != 0 && sn[0] != '\0');
    pon_status_add_bool(&snap.groups[2], "registration_id_configured",
                        strcmp(reg, "default-zero") != 0 && reg[0] != '\0');

    pon_status_add_bool(&snap.groups[3], "data_path_configured", dp_cfg);
    pon_status_add_bool(&snap.groups[3], "service_ready", svc_ready);

    pon_status_add_u32(&snap.groups[4], "rx_start_count", 1);
    pon_status_add_u64(&snap.groups[4], "xgtc_rx", 0);
    pon_status_add_u64(&snap.groups[4], "upstream_bursts_tx", 0);
    pon_status_add_u64(&snap.groups[4], "ploamd_rx", 0);
    pon_status_add_u64(&snap.groups[4], "ploamu_tx", 0);
    pon_status_add_u64(&snap.groups[4], "xgem_rx", 0);
    pon_status_add_u64(&snap.groups[4], "xgem_tx", 0);

    pon_status_convert_optics(&snap);
    return pon_status_format(&snap, as_json, buf, cap);
}

const pon_hal_ops_t pon_hal_mock_ops = {
    .name = "mock",
    .open = mock_open,
    .close = mock_close,
    .read_hw_identity = mock_read_hw_identity,
    .get_mode = mock_get_mode,
    .set_mode = mock_set_mode,
    .set_identity = mock_set_identity,
    .get_identity_text = mock_get_identity_text,
    .read_datapath = mock_read_datapath,
    .apply_datapath = mock_apply_datapath,
    .clear_datapath = mock_clear_datapath,
    .install_omci_msk = mock_install_omci_msk,
    .set_service_ready = mock_set_service_ready,
    .format_status = mock_format_status,
};

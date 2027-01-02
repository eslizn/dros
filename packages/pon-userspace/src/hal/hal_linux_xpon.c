/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "pon/buf.h"
#include "pon/hal_internal.h"
#include "pon/pkt_sock.h"

#include <errno.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define XPON_GENL_NAME    "xpon"
#define XPON_GENL_VERSION 1

enum {
    XPON_CMD_UNSPEC = 0,
    XPON_CMD_GET_LINE = 1,
    XPON_CMD_SET_LINE = 2,
    XPON_CMD_GET_STATUS = 3,
};

enum {
    XPON_ATTR_UNSPEC = 0,
    XPON_ATTR_IFINDEX = 1,
    XPON_ATTR_MODE = 2,
    XPON_ATTR_ACTIVE_MODE = 3,
    XPON_ATTR_LINE = 4,
    XPON_ATTR_FRONTEND = 5,
    XPON_ATTR_REGISTRATION = 6,
    XPON_ATTR_DATAPATH = 7,
    XPON_ATTR_COUNTERS = 8,
};

struct pon_hal_ctx {
    char pon_dev[32];
};

typedef enum {
    NK_STR = 0,
    NK_BOOL,
    NK_U32,
    NK_S32,
    NK_U64,
} nl_field_kind_t;

typedef struct {
    const char *name;
    nl_field_kind_t kind;
} nl_field_def_t;

static const nl_field_def_t g_line_fields[] = {
    {"configured_mode", NK_STR},
    {"active_mode", NK_STR},
    {"mode_pending", NK_BOOL},
    {"lifecycle", NK_STR},
    {"last_start_error", NK_S32},
    {"optical_signal", NK_BOOL},
    {"rx_active", NK_BOOL},
    {"phy_ready", NK_BOOL},
    {"xgtc_sync", NK_STR},
    {"pcs_sync", NK_BOOL},
    {"pcs_profile_valid", NK_BOOL},
    {"pcs_profile", NK_STR},
};

static const nl_field_def_t g_frontend_fields[] = {
    {"error", NK_S32},
    {"calibration", NK_STR},
    {"tx_gate_enabled", NK_BOOL},
    {"temperature_8472", NK_S32},
    {"voltage_8472", NK_U32},
    {"tx_bias_8472", NK_U32},
    {"tx_power_8472", NK_U32},
    {"rx_power_8472", NK_U32},
};

static const nl_field_def_t g_reg_fields[] = {
    {"onu_state", NK_STR},
    {"onu_id_valid", NK_BOOL},
    {"onu_id", NK_U32},
    {"mpcp_state", NK_STR},
    {"llid_valid", NK_BOOL},
    {"llid", NK_U32},
    {"upstream_tx_armed", NK_BOOL},
    {"serial_configured", NK_BOOL},
    {"registration_id_configured", NK_BOOL},
};

static const nl_field_def_t g_datapath_fields[] = {
    {"data_path_configured", NK_BOOL},
    {"service_ready", NK_BOOL},
};

static const nl_field_def_t g_counter_fields[] = {
    {"rx_start_count", NK_U32},
    {"xgtc_rx", NK_U64},
    {"upstream_bursts_tx", NK_U64},
    {"ploamd_rx", NK_U64},
    {"ploamu_tx", NK_U64},
    {"xgem_rx", NK_U64},
    {"xgem_tx", NK_U64},
    {"discovery_gates", NK_U32},
    {"register_requests", NK_U32},
    {"register_messages", NK_U32},
    {"register_acks", NK_U32},
    {"register_nacks", NK_U32},
    {"mpcp_timeouts", NK_U32},
    {"mac_errors", NK_U32},
    {"sync_losses", NK_U32},
    {"recoveries", NK_U32},
    {"full_reinitializations", NK_U32},
};

static size_t align4(size_t n)
{
    return (n + 3u) & ~3u;
}

static int nl_append_attr(uint8_t *msg, size_t cap, size_t *len, uint16_t type,
                          const void *data, size_t data_len)
{
    size_t attr_len = 4u + data_len;
    size_t padded = align4(attr_len);
    uint16_t hdr[2];

    if (*len + padded > cap)
        return -ENOSPC;
    hdr[0] = (uint16_t)attr_len;
    hdr[1] = type;
    memcpy(msg + *len, hdr, 4);
    if (data_len > 0)
        memcpy(msg + *len + 4, data, data_len);
    if (padded > attr_len)
        memset(msg + *len + attr_len, 0, padded - attr_len);
    *len += padded;
    return 0;
}

static int nl_open(void)
{
    struct sockaddr_nl local;
    int fd;

    fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC);
    if (fd < 0)
        return -errno;
    memset(&local, 0, sizeof(local));
    local.nl_family = AF_NETLINK;
    if (bind(fd, (struct sockaddr *)&local, sizeof(local)) < 0) {
        int e = errno;
        close(fd);
        return -e;
    }
    return fd;
}

static int nl_genl_request(int fd, uint16_t msg_type, uint8_t cmd, uint8_t version,
                           bool want_ack, const uint8_t *attrs, size_t attrs_len,
                           uint8_t *reply_buf, size_t reply_cap, size_t *reply_len)
{
    uint8_t req[512];
    struct nlmsghdr nlh;
    struct genlmsghdr gh;
    struct sockaddr_nl kernel;
    uint32_t seq = 1;
    ssize_t sent;

    if (sizeof(nlh) + sizeof(gh) + attrs_len > sizeof(req))
        return -ENOSPC;
    memset(&nlh, 0, sizeof(nlh));
    nlh.nlmsg_len = (uint32_t)(sizeof(nlh) + sizeof(gh) + attrs_len);
    nlh.nlmsg_type = msg_type;
    nlh.nlmsg_flags = (uint16_t)(NLM_F_REQUEST | (want_ack ? NLM_F_ACK : 0));
    nlh.nlmsg_seq = seq;

    memset(&gh, 0, sizeof(gh));
    gh.cmd = cmd;
    gh.version = version;

    memcpy(req, &nlh, sizeof(nlh));
    memcpy(req + sizeof(nlh), &gh, sizeof(gh));
    if (attrs_len > 0)
        memcpy(req + sizeof(nlh) + sizeof(gh), attrs, attrs_len);

    memset(&kernel, 0, sizeof(kernel));
    kernel.nl_family = AF_NETLINK;

    sent = sendto(fd, req, nlh.nlmsg_len, 0, (struct sockaddr *)&kernel, sizeof(kernel));
    if (sent < 0)
        return -errno;

    for (;;) {
        uint8_t buf[8192];
        ssize_t recvd = recv(fd, buf, sizeof(buf), 0);
        size_t off = 0;

        if (recvd < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        while (off + sizeof(struct nlmsghdr) <= (size_t)recvd) {
            struct nlmsghdr hdr;
            memcpy(&hdr, buf + off, sizeof(hdr));
            if (hdr.nlmsg_len < sizeof(hdr) || off + hdr.nlmsg_len > (size_t)recvd)
                return -EPROTO;
            if (hdr.nlmsg_seq == seq) {
                if (hdr.nlmsg_type == NLMSG_ERROR) {
                    struct nlmsgerr nlerr;
                    if (hdr.nlmsg_len < sizeof(hdr) + sizeof(nlerr.error))
                        return -EPROTO;
                    memcpy(&nlerr.error, buf + off + sizeof(hdr), sizeof(nlerr.error));
                    if (reply_len)
                        *reply_len = 0;
                    return nlerr.error;
                }
                if (hdr.nlmsg_len < sizeof(hdr) + sizeof(struct genlmsghdr))
                    return -EPROTO;
                {
                    size_t plen = hdr.nlmsg_len - (sizeof(hdr) + sizeof(struct genlmsghdr));
                    if (reply_buf && reply_cap > 0) {
                        if (plen > reply_cap)
                            return -ENOSPC;
                        memcpy(reply_buf, buf + off + sizeof(hdr) + sizeof(struct genlmsghdr), plen);
                    }
                    if (reply_len)
                        *reply_len = plen;
                }
                return 0;
            }
            off += align4(hdr.nlmsg_len);
        }
    }
}

static int nl_get_xpon_family(int fd, uint16_t *family_id)
{
    uint8_t attrs[64];
    size_t attrs_len = 0;
    uint8_t reply[2048];
    size_t reply_len = 0;
    size_t off = 0;
    int rc;

    rc = nl_append_attr(attrs, sizeof(attrs), &attrs_len, CTRL_ATTR_FAMILY_NAME,
                        XPON_GENL_NAME, strlen(XPON_GENL_NAME) + 1);
    if (rc != 0)
        return rc;

    rc = nl_genl_request(fd, GENL_ID_CTRL, CTRL_CMD_GETFAMILY, 1, false,
                         attrs, attrs_len, reply, sizeof(reply), &reply_len);
    if (rc != 0)
        return rc;

    while (off + 4 <= reply_len) {
        uint16_t alen, atype;
        memcpy(&alen, reply + off, 2);
        memcpy(&atype, reply + off + 2, 2);
        atype &= 0x3FFFu;
        if (alen < 4 || off + alen > reply_len)
            return -EPROTO;
        if (atype == CTRL_ATTR_FAMILY_ID && alen == 6) {
            memcpy(family_id, reply + off + 4, 2);
            return 0;
        }
        off += align4(alen);
    }
    return -ENOENT;
}

static int xpon_sysfs_read(const char *pon_dev, const char *attr, char *buf, size_t cap)
{
    char path[160];
    FILE *fp;
    size_t n;

    snprintf(path, sizeof(path), "/sys/class/net/%s/xpon/%s", pon_dev, attr);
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

static int xpon_sysfs_write(const char *pon_dev, const char *attr, const char *val)
{
    char path[160];
    FILE *fp;
    size_t len = strlen(val);
    int rc = 0;

    snprintf(path, sizeof(path), "/sys/class/net/%s/xpon/%s", pon_dev, attr);
    fp = fopen(path, "w");
    if (!fp)
        return -errno;
    if (fwrite(val, 1, len, fp) != len)
        rc = -(errno ? errno : EIO);
    if (fflush(fp) != 0 && rc == 0)
        rc = -(errno ? errno : EIO);
    if (fclose(fp) != 0 && rc == 0)
        rc = -(errno ? errno : EIO);
    if (rc == -EWOULDBLOCK)
        rc = -EAGAIN;
    return rc;
}

static int xpon_open(const char *pon_dev, pon_hal_ctx_t **out)
{
    char path[160];
    pon_hal_ctx_t *ctx;

    if (!pon_dev || !*pon_dev || !out)
        return -EINVAL;
    snprintf(path, sizeof(path), "/sys/class/net/%s/xpon/serial_number", pon_dev);
    if (access(path, F_OK) != 0)
        return -ENOENT;
    ctx = calloc(1, sizeof(*ctx));
    if (!ctx)
        return -ENOMEM;
    snprintf(ctx->pon_dev, sizeof(ctx->pon_dev), "%s", pon_dev);
    *out = ctx;
    return 0;
}

static void xpon_close(pon_hal_ctx_t *ctx)
{
    free(ctx);
}

static int xpon_read_hw_identity(pon_hal_ctx_t *ctx, pon_hw_identity_t *out)
{
    char sn_buf[64];

    if (!ctx || !out)
        return -EINVAL;
    memset(out, 0, sizeof(*out));

    if (xpon_sysfs_read(ctx->pon_dev, "active_serial_number", sn_buf, sizeof(sn_buf)) == 0) {
        if (strlen(sn_buf) == 16 && pon_hex_decode(sn_buf, out->active_serial, 8) == 8)
            out->has_active_serial = true;
    }
    (void)pon_netdev_read_mac(ctx->pon_dev, out->mac_addr);
    pon_read_dt_identity(out->dt_model, sizeof(out->dt_model), out->chipset_id);
    pon_read_os_release_version(out->os_version, sizeof(out->os_version));
    return 0;
}

static int xpon_get_mode(pon_hal_ctx_t *ctx, pon_line_mode_t *configured,
                         pon_line_mode_t *active, bool *pending)
{
    unsigned int ifindex = 0;
    uint16_t family = 0;
    uint8_t attrs[32];
    size_t attrs_len = 0;
    uint8_t reply[512];
    size_t reply_len = 0;
    size_t off = 0;
    pon_line_mode_t cfg_m = PON_MODE_UNKNOWN;
    pon_line_mode_t act_m = PON_MODE_UNKNOWN;
    int fd, rc;

    if (!ctx)
        return -EINVAL;
    rc = pon_netdev_ifindex(ctx->pon_dev, &ifindex);
    if (rc != 0)
        return rc;

    fd = nl_open();
    if (fd < 0)
        return fd;
    rc = nl_get_xpon_family(fd, &family);
    if (rc == 0) {
        uint32_t idx = (uint32_t)ifindex;
        rc = nl_append_attr(attrs, sizeof(attrs), &attrs_len, XPON_ATTR_IFINDEX, &idx, sizeof(idx));
    }
    if (rc == 0) {
        rc = nl_genl_request(fd, family, XPON_CMD_GET_LINE, XPON_GENL_VERSION, false,
                             attrs, attrs_len, reply, sizeof(reply), &reply_len);
    }
    close(fd);
    if (rc != 0)
        return rc;

    while (off + 4 <= reply_len) {
        uint16_t alen, atype;
        memcpy(&alen, reply + off, 2);
        memcpy(&atype, reply + off + 2, 2);
        atype &= 0x3FFFu;
        if (alen < 4 || off + alen > reply_len)
            return -EPROTO;
        if (alen == 5) {
            uint8_t v = reply[off + 4];
            if (atype == XPON_ATTR_MODE && v >= PON_MODE_GPON && v <= PON_MODE_EPON_10G_10G)
                cfg_m = (pon_line_mode_t)v;
            else if (atype == XPON_ATTR_ACTIVE_MODE && v >= PON_MODE_GPON && v <= PON_MODE_EPON_10G_10G)
                act_m = (pon_line_mode_t)v;
        }
        off += align4(alen);
    }

    if (cfg_m == PON_MODE_UNKNOWN)
        return -EPROTO;
    if (configured)
        *configured = cfg_m;
    if (active)
        *active = act_m;
    if (pending)
        *pending = (act_m != PON_MODE_UNKNOWN && act_m != cfg_m);
    return 0;
}

static int xpon_set_mode(pon_hal_ctx_t *ctx, pon_line_mode_t mode)
{
    unsigned int ifindex = 0;
    uint16_t family = 0;
    uint8_t attrs[32];
    size_t attrs_len = 0;
    uint8_t mbyte = (uint8_t)mode;
    int fd, rc;

    if (!ctx || mode < PON_MODE_GPON || mode > PON_MODE_EPON_10G_10G)
        return -EINVAL;
    rc = pon_netdev_ifindex(ctx->pon_dev, &ifindex);
    if (rc != 0)
        return rc;

    fd = nl_open();
    if (fd < 0)
        return fd;
    rc = nl_get_xpon_family(fd, &family);
    if (rc == 0) {
        uint32_t idx = (uint32_t)ifindex;
        rc = nl_append_attr(attrs, sizeof(attrs), &attrs_len, XPON_ATTR_IFINDEX, &idx, sizeof(idx));
    }
    if (rc == 0)
        rc = nl_append_attr(attrs, sizeof(attrs), &attrs_len, XPON_ATTR_MODE, &mbyte, sizeof(mbyte));
    if (rc == 0) {
        rc = nl_genl_request(fd, family, XPON_CMD_SET_LINE, XPON_GENL_VERSION, true,
                             attrs, attrs_len, NULL, 0, NULL);
    }
    close(fd);
    return rc;
}

static int xpon_set_identity(pon_hal_ctx_t *ctx, const char *norm_serial, const char *norm_reg_id)
{
    char line[128];
    int rc;

    if (!ctx)
        return -EINVAL;
    if (norm_serial && *norm_serial) {
        snprintf(line, sizeof(line), "%s\n", norm_serial);
        rc = xpon_sysfs_write(ctx->pon_dev, "serial_number", line);
        if (rc != 0)
            return rc;
    }
    if (norm_reg_id && *norm_reg_id) {
        snprintf(line, sizeof(line), "%s\n", norm_reg_id);
        rc = xpon_sysfs_write(ctx->pon_dev, "registration_id", line);
        if (rc != 0)
            return rc;
    }
    return 0;
}

static int xpon_get_identity_text(pon_hal_ctx_t *ctx, char *sn, size_t sn_cap,
                                  char *active_sn, size_t act_cap, char *reg, size_t reg_cap)
{
    int rc;

    if (!ctx)
        return -EINVAL;
    if (sn && sn_cap > 0) {
        rc = xpon_sysfs_read(ctx->pon_dev, "serial_number", sn, sn_cap);
        if (rc != 0)
            return rc;
    }
    if (active_sn && act_cap > 0) {
        rc = xpon_sysfs_read(ctx->pon_dev, "active_serial_number", active_sn, act_cap);
        if (rc != 0)
            return rc;
    }
    if (reg && reg_cap > 0) {
        rc = xpon_sysfs_read(ctx->pon_dev, "registration_id", reg, reg_cap);
        if (rc != 0)
            return rc;
    }
    return 0;
}

static int xpon_read_datapath(pon_hal_ctx_t *ctx, pon_datapath_spec_t *out,
                              bool *configured, uint32_t *pending_count)
{
    char buf[4096];
    int rc;

    if (!ctx)
        return -EINVAL;
    rc = xpon_sysfs_read(ctx->pon_dev, "data_path", buf, sizeof(buf));
    if (rc != 0)
        return rc;
    return pon_datapath_parse_text(buf, out, configured, pending_count);
}

static int xpon_apply_datapath(pon_hal_ctx_t *ctx, const pon_datapath_spec_t *spec)
{
    char buf[2048];
    int rc;

    if (!ctx || !spec)
        return -EINVAL;
    rc = pon_datapath_format_replace(spec, buf, sizeof(buf));
    if (rc != 0)
        return rc;
    return xpon_sysfs_write(ctx->pon_dev, "data_path", buf);
}

static int xpon_clear_datapath(pon_hal_ctx_t *ctx)
{
    if (!ctx)
        return -EINVAL;
    return xpon_sysfs_write(ctx->pon_dev, "data_path", "clear\n");
}

static int xpon_install_omci_msk(pon_hal_ctx_t *ctx, const uint8_t msk[16])
{
    char hex[34];

    if (!ctx || !msk)
        return -EINVAL;
    pon_hex_encode(msk, 16, hex);
    hex[32] = '\n';
    hex[33] = '\0';
    return xpon_sysfs_write(ctx->pon_dev, "omci_msk", hex);
}

static int xpon_set_service_ready(pon_hal_ctx_t *ctx, bool ready)
{
    if (!ctx)
        return -EINVAL;
    return xpon_sysfs_write(ctx->pon_dev, "service_ready", ready ? "1\n" : "0\n");
}

static void parse_status_group(pon_status_group_t *g, const nl_field_def_t *defs,
                               size_t ndefs, const uint8_t *data, size_t data_len)
{
    size_t off = 0;

    while (off + 4 <= data_len) {
        uint16_t alen, atype;
        size_t payload_len;
        const uint8_t *val;
        const nl_field_def_t *def;

        memcpy(&alen, data + off, 2);
        memcpy(&atype, data + off + 2, 2);
        atype &= 0x3FFFu;
        if (alen < 4 || off + alen > data_len)
            break;
        payload_len = (size_t)alen - 4u;
        val = data + off + 4;
        if (atype >= 1 && atype <= ndefs) {
            def = &defs[atype - 1];
            switch (def->kind) {
            case NK_STR:
                if (payload_len > 0 && val[payload_len - 1] == '\0')
                    pon_status_add_text(g, def->name, (const char *)val);
                break;
            case NK_BOOL:
                if (payload_len == 1 && val[0] <= 1)
                    pon_status_add_bool(g, def->name, val[0] != 0);
                break;
            case NK_U32:
                if (payload_len == 4) {
                    uint32_t v;
                    memcpy(&v, val, 4);
                    pon_status_add_u32(g, def->name, v);
                }
                break;
            case NK_S32:
                if (payload_len == 4) {
                    int32_t v;
                    memcpy(&v, val, 4);
                    pon_status_add_s32(g, def->name, v);
                }
                break;
            case NK_U64:
                if (payload_len == 8) {
                    uint64_t v;
                    memcpy(&v, val, 8);
                    pon_status_add_u64(g, def->name, v);
                }
                break;
            }
        }
        off += align4(alen);
    }
}

static int xpon_format_status(pon_hal_ctx_t *ctx, bool as_json, char *buf, size_t cap)
{
    unsigned int ifindex = 0;
    uint16_t family = 0;
    uint8_t attrs[32];
    size_t attrs_len = 0;
    uint8_t reply[4096];
    size_t reply_len = 0;
    size_t off = 0;
    pon_status_snapshot_t snap;
    int fd, rc;

    if (!ctx || !buf || cap == 0)
        return -EINVAL;
    rc = pon_netdev_ifindex(ctx->pon_dev, &ifindex);
    if (rc != 0)
        return rc;

    fd = nl_open();
    if (fd < 0)
        return fd;
    rc = nl_get_xpon_family(fd, &family);
    if (rc == 0) {
        uint32_t idx = (uint32_t)ifindex;
        rc = nl_append_attr(attrs, sizeof(attrs), &attrs_len, XPON_ATTR_IFINDEX, &idx, sizeof(idx));
    }
    if (rc == 0) {
        rc = nl_genl_request(fd, family, XPON_CMD_GET_STATUS, XPON_GENL_VERSION, false,
                             attrs, attrs_len, reply, sizeof(reply), &reply_len);
    }
    close(fd);
    if (rc != 0)
        return rc;

    pon_status_snapshot_init(&snap);
    while (off + 4 <= reply_len) {
        uint16_t alen, atype;
        const uint8_t *gdata;
        size_t gsize;

        memcpy(&alen, reply + off, 2);
        memcpy(&atype, reply + off + 2, 2);
        atype &= 0x3FFFu;
        if (alen < 4 || off + alen > reply_len)
            return -EPROTO;
        gdata = reply + off + 4;
        gsize = (size_t)alen - 4u;

        switch (atype) {
        case XPON_ATTR_LINE:
            parse_status_group(&snap.groups[0], g_line_fields,
                               sizeof(g_line_fields) / sizeof(g_line_fields[0]), gdata, gsize);
            break;
        case XPON_ATTR_FRONTEND:
            parse_status_group(&snap.groups[1], g_frontend_fields,
                               sizeof(g_frontend_fields) / sizeof(g_frontend_fields[0]), gdata, gsize);
            break;
        case XPON_ATTR_REGISTRATION:
            parse_status_group(&snap.groups[2], g_reg_fields,
                               sizeof(g_reg_fields) / sizeof(g_reg_fields[0]), gdata, gsize);
            break;
        case XPON_ATTR_DATAPATH:
            parse_status_group(&snap.groups[3], g_datapath_fields,
                               sizeof(g_datapath_fields) / sizeof(g_datapath_fields[0]), gdata, gsize);
            break;
        case XPON_ATTR_COUNTERS:
            parse_status_group(&snap.groups[4], g_counter_fields,
                               sizeof(g_counter_fields) / sizeof(g_counter_fields[0]), gdata, gsize);
            break;
        default:
            break;
        }
        off += align4(alen);
    }

    pon_status_convert_optics(&snap);
    return pon_status_format(&snap, as_json, buf, cap);
}

const pon_hal_ops_t pon_hal_linux_xpon_ops = {
    .name = "linux-xpon",
    .open = xpon_open,
    .close = xpon_close,
    .read_hw_identity = xpon_read_hw_identity,
    .get_mode = xpon_get_mode,
    .set_mode = xpon_set_mode,
    .set_identity = xpon_set_identity,
    .get_identity_text = xpon_get_identity_text,
    .read_datapath = xpon_read_datapath,
    .apply_datapath = xpon_apply_datapath,
    .clear_datapath = xpon_clear_datapath,
    .install_omci_msk = xpon_install_omci_msk,
    .set_service_ready = xpon_set_service_ready,
    .format_status = xpon_format_status,
};

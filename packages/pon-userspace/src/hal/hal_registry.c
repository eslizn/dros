/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L

#include "pon/buf.h"
#include "pon/hal_internal.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static int is_hex_str(const char *s, size_t len)
{
    size_t i;

    for (i = 0; i < len; i++) {
        if (!isxdigit((unsigned char)s[i]))
            return 0;
    }
    return 1;
}

static const char *trim_view(const char *s, size_t *out_len)
{
    size_t len;

    while (*s && isspace((unsigned char)*s))
        s++;
    len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1]))
        len--;
    *out_len = len;
    return s;
}

int pon_normalize_serial(const char *input, char *out, size_t out_cap)
{
    size_t len, i;
    const char *s;

    if (!input || !out || out_cap < 8)
        return -EINVAL;
    s = trim_view(input, &len);
    if (len == 0 || (len == 7 && strncasecmp(s, "default", 7) == 0)) {
        snprintf(out, out_cap, "default");
        return 0;
    }
    if (len == 16 && is_hex_str(s, 16)) {
        if (out_cap < 17)
            return -ENOSPC;
        for (i = 0; i < 16; i++)
            out[i] = (char)tolower((unsigned char)s[i]);
        out[16] = '\0';
        return 0;
    }
    if (len == 12) {
        bool ok = true;
        for (i = 0; i < 4; i++) {
            if (!isalnum((unsigned char)s[i]))
                ok = false;
        }
        if (ok && is_hex_str(s + 4, 8)) {
            if (out_cap < 17)
                return -ENOSPC;
            pon_hex_encode((const uint8_t *)s, 4, out);
            for (i = 0; i < 8; i++)
                out[8 + i] = (char)tolower((unsigned char)s[4 + i]);
            out[16] = '\0';
            return 0;
        }
    }
    return -EINVAL;
}

int pon_normalize_registration_id(const char *input, char *out, size_t out_cap)
{
    size_t len, i;
    const char *s;
    const char *text;
    size_t text_len;
    uint8_t padded[36];

    if (!input || !out || out_cap < 8)
        return -EINVAL;
    s = trim_view(input, &len);
    if (len == 0 || (len == 7 && strncasecmp(s, "default", 7) == 0)) {
        snprintf(out, out_cap, "default");
        return 0;
    }
    if (len >= 4 && strncmp(s, "hex:", 4) == 0) {
        const char *raw = s + 4;
        size_t rlen = len - 4;
        if (rlen == 72 && is_hex_str(raw, 72)) {
            if (out_cap < 73)
                return -ENOSPC;
            for (i = 0; i < 72; i++)
                out[i] = (char)tolower((unsigned char)raw[i]);
            out[72] = '\0';
            return 0;
        }
        return -EINVAL;
    }
    if (len == 72 && is_hex_str(s, 72)) {
        if (out_cap < 73)
            return -ENOSPC;
        for (i = 0; i < 72; i++)
            out[i] = (char)tolower((unsigned char)s[i]);
        out[72] = '\0';
        return 0;
    }
    if (len >= 5 && strncmp(s, "text:", 5) == 0) {
        text = s + 5;
        text_len = len - 5;
    } else {
        text = s;
        text_len = len;
    }
    if (text_len > 36)
        return -EINVAL;
    if (out_cap < 73)
        return -ENOSPC;
    memset(padded, 0, sizeof(padded));
    if (text_len > 0)
        memcpy(padded, text, text_len);
    pon_hex_encode(padded, sizeof(padded), out);
    return 0;
}

const pon_hal_ops_t *pon_hal_select(const char *driver_name, const char *pon_dev)
{
    const char *mock_dir;

    if (driver_name && *driver_name && strcmp(driver_name, "auto") != 0) {
        if (strcmp(driver_name, "mock") == 0)
            return &pon_hal_mock_ops;
        if (strcmp(driver_name, "linux-xpon") == 0 || strcmp(driver_name, "xpon") == 0)
            return &pon_hal_linux_xpon_ops;
        return NULL;
    }

    mock_dir = getenv("PON_MOCK_DIR");
    if (mock_dir && *mock_dir)
        return &pon_hal_mock_ops;

    if (pon_dev && *pon_dev) {
        char path[160];
        struct stat st;
        snprintf(path, sizeof(path), "/sys/class/net/%s/xpon/serial_number", pon_dev);
        if (stat(path, &st) == 0)
            return &pon_hal_linux_xpon_ops;
    }
    return NULL;
}

void pon_status_snapshot_init(pon_status_snapshot_t *snap)
{
    static const char *const names[5] = {
        "line", "frontend", "registration", "datapath", "counters"
    };
    int i;

    memset(snap, 0, sizeof(*snap));
    for (i = 0; i < 5; i++)
        snap->groups[i].name = names[i];
}

static pon_status_field_t *alloc_field(pon_status_group_t *g, const char *name, pon_status_val_kind_t kind)
{
    pon_status_field_t *f;

    if (!g || g->count >= 24)
        return NULL;
    f = &g->fields[g->count++];
    f->name = name;
    f->kind = kind;
    return f;
}

void pon_status_add_text(pon_status_group_t *g, const char *name, const char *val)
{
    pon_status_field_t *f = alloc_field(g, name, PON_SV_TEXT);
    if (f)
        snprintf(f->v.text, sizeof(f->v.text), "%s", val ? val : "");
}

void pon_status_add_bool(pon_status_group_t *g, const char *name, bool val)
{
    pon_status_field_t *f = alloc_field(g, name, PON_SV_BOOL);
    if (f)
        f->v.b = val;
}

void pon_status_add_s32(pon_status_group_t *g, const char *name, int32_t val)
{
    pon_status_field_t *f = alloc_field(g, name, PON_SV_S32);
    if (f)
        f->v.s32 = val;
}

void pon_status_add_u32(pon_status_group_t *g, const char *name, uint32_t val)
{
    pon_status_field_t *f = alloc_field(g, name, PON_SV_U32);
    if (f)
        f->v.u32 = val;
}

void pon_status_add_u64(pon_status_group_t *g, const char *name, uint64_t val)
{
    pon_status_field_t *f = alloc_field(g, name, PON_SV_U64);
    if (f)
        f->v.u64 = val;
}

void pon_status_convert_optics(pon_status_snapshot_t *snap)
{
    pon_status_group_t *fe;
    size_t i;

    if (!snap)
        return;
    fe = &snap->groups[1];
    for (i = 0; i < fe->count; i++) {
        pon_status_field_t *f = &fe->fields[i];
        if (strcmp(f->name, "temperature_8472") == 0 && f->kind == PON_SV_S32) {
            double val = (double)f->v.s32 / 256.0;
            f->name = "temperature_celsius";
            f->kind = PON_SV_DOUBLE;
            f->v.f64 = val;
        } else if (strcmp(f->name, "voltage_8472") == 0 && f->kind == PON_SV_U32) {
            double val = (double)f->v.u32 * 0.0001;
            f->name = "voltage_volts";
            f->kind = PON_SV_DOUBLE;
            f->v.f64 = val;
        } else if (strcmp(f->name, "tx_bias_8472") == 0 && f->kind == PON_SV_U32) {
            double val = (double)f->v.u32 * 0.002;
            f->name = "tx_bias_ma";
            f->kind = PON_SV_DOUBLE;
            f->v.f64 = val;
        } else if ((strcmp(f->name, "tx_power_8472") == 0 ||
                    strcmp(f->name, "rx_power_8472") == 0) &&
                   (f->kind == PON_SV_U32 || f->kind == PON_SV_S32)) {
            double raw = (f->kind == PON_SV_U32) ? (double)f->v.u32 : (double)f->v.s32;
            double dbm = (raw <= 0.0) ? -40.0 : (10.0 * log10(raw) - 40.0);
            f->name = (strcmp(f->name, "tx_power_8472") == 0) ? "tx_power_dbm" : "rx_power_dbm";
            f->kind = PON_SV_DOUBLE;
            f->v.f64 = dbm;
        }
    }
}

static size_t json_escape(char *dst, size_t cap, const char *src)
{
    size_t pos = 0;

    if (cap == 0)
        return 0;
    if (pos + 1 < cap)
        dst[pos++] = '"';
    for (; src && *src && pos + 6 < cap; src++) {
        unsigned char c = (unsigned char)*src;
        switch (c) {
        case '"':
            dst[pos++] = '\\';
            dst[pos++] = '"';
            break;
        case '\\':
            dst[pos++] = '\\';
            dst[pos++] = '\\';
            break;
        case '\n':
            dst[pos++] = '\\';
            dst[pos++] = 'n';
            break;
        case '\r':
            dst[pos++] = '\\';
            dst[pos++] = 'r';
            break;
        case '\t':
            dst[pos++] = '\\';
            dst[pos++] = 't';
            break;
        default:
            if (c < 0x20u) {
                int n = snprintf(dst + pos, cap - pos, "\\u%04x", c);
                if (n > 0)
                    pos += (size_t)n;
            } else {
                dst[pos++] = (char)c;
            }
            break;
        }
    }
    if (pos + 1 < cap)
        dst[pos++] = '"';
    dst[pos] = '\0';
    return pos;
}

static int cmp_field_name(const void *a, const void *b)
{
    const pon_status_field_t *fa = (const pon_status_field_t *)a;
    const pon_status_field_t *fb = (const pon_status_field_t *)b;
    return strcmp(fa->name, fb->name);
}

static void append_str(char *buf, size_t cap, size_t *pos, const char *s)
{
    size_t rem;
    size_t n;

    if (*pos + 1 >= cap)
        return;
    rem = cap - *pos - 1;
    n = strlen(s);
    if (n > rem)
        n = rem;
    memcpy(buf + *pos, s, n);
    *pos += n;
    buf[*pos] = '\0';
}

int pon_status_format(const pon_status_snapshot_t *snap, bool as_json, char *buf, size_t cap)
{
    size_t pos = 0;
    int gi;

    if (!snap || !buf || cap < 2)
        return -EINVAL;
    buf[0] = '\0';

    if (as_json) {
        static const int json_order[5] = {4, 3, 1, 0, 2};
        bool first_group = true;

        append_str(buf, cap, &pos, "{\"schema_version\":1");
        for (gi = 0; gi < 5; gi++) {
            pon_status_group_t grp = snap->groups[json_order[gi]];
            size_t fi;

            if (grp.count == 0)
                continue;
            qsort(grp.fields, grp.count, sizeof(grp.fields[0]), cmp_field_name);
            append_str(buf, cap, &pos, first_group ? "," : ",");
            first_group = false;
            pos += json_escape(buf + pos, cap - pos, grp.name);
            append_str(buf, cap, &pos, ":{");
            for (fi = 0; fi < grp.count; fi++) {
                const pon_status_field_t *f = &grp.fields[fi];
                char tmp[160];

                if (fi > 0)
                    append_str(buf, cap, &pos, ",");
                pos += json_escape(buf + pos, cap - pos, f->name);
                append_str(buf, cap, &pos, ":");
                switch (f->kind) {
                case PON_SV_TEXT:
                    pos += json_escape(buf + pos, cap - pos, f->v.text);
                    break;
                case PON_SV_BOOL:
                    append_str(buf, cap, &pos, f->v.b ? "true" : "false");
                    break;
                case PON_SV_S32:
                    snprintf(tmp, sizeof(tmp), "%d", (int)f->v.s32);
                    append_str(buf, cap, &pos, tmp);
                    break;
                case PON_SV_U32:
                    snprintf(tmp, sizeof(tmp), "%u", (unsigned int)f->v.u32);
                    append_str(buf, cap, &pos, tmp);
                    break;
                case PON_SV_U64:
                    snprintf(tmp, sizeof(tmp), "\"%llu\"", (unsigned long long)f->v.u64);
                    append_str(buf, cap, &pos, tmp);
                    break;
                case PON_SV_DOUBLE:
                    snprintf(tmp, sizeof(tmp), "%.4f", f->v.f64);
                    append_str(buf, cap, &pos, tmp);
                    break;
                }
            }
            append_str(buf, cap, &pos, "}");
        }
        append_str(buf, cap, &pos, "}\n");
        return 0;
    }

    for (gi = 0; gi < 5; gi++) {
        pon_status_group_t grp = snap->groups[gi];
        char hdr[64];
        size_t fi;

        if (grp.count == 0)
            continue;
        qsort(grp.fields, grp.count, sizeof(grp.fields[0]), cmp_field_name);
        if (pos > 0)
            append_str(buf, cap, &pos, "\n");
        snprintf(hdr, sizeof(hdr), "[%s]\n", grp.name);
        append_str(buf, cap, &pos, hdr);
        for (fi = 0; fi < grp.count; fi++) {
            const pon_status_field_t *f = &grp.fields[fi];
            char line[192];

            switch (f->kind) {
            case PON_SV_TEXT:
                snprintf(line, sizeof(line), "%s: %s\n", f->name, f->v.text);
                break;
            case PON_SV_BOOL:
                snprintf(line, sizeof(line), "%s: %d\n", f->name, f->v.b ? 1 : 0);
                break;
            case PON_SV_S32:
                snprintf(line, sizeof(line), "%s: %d\n", f->name, (int)f->v.s32);
                break;
            case PON_SV_U32:
                snprintf(line, sizeof(line), "%s: %u\n", f->name, (unsigned int)f->v.u32);
                break;
            case PON_SV_U64:
                snprintf(line, sizeof(line), "%s: %llu\n", f->name, (unsigned long long)f->v.u64);
                break;
            case PON_SV_DOUBLE:
                snprintf(line, sizeof(line), "%s: %.2f\n", f->name, f->v.f64);
                break;
            }
            append_str(buf, cap, &pos, line);
        }
    }
    return 0;
}

int pon_datapath_parse_text(const char *text, pon_datapath_spec_t *out,
                            bool *configured, uint32_t *pending_count)
{
    const char *p;
    int cfg = 0;
    unsigned int count = 0;
    unsigned int pending = 0;

    if (!text)
        return -EINVAL;
    if (out)
        memset(out, 0, sizeof(*out));
    if (configured)
        *configured = false;
    if (pending_count)
        *pending_count = 0;

    p = strstr(text, "configured=");
    if (p)
        sscanf(p, "configured=%d", &cfg);
    p = strstr(text, "count=");
    if (p)
        sscanf(p, "count=%u", &count);
    p = strstr(text, "pending=");
    if (p)
        sscanf(p, "pending=%u", &pending);

    if (configured)
        *configured = (cfg != 0);
    if (pending_count)
        *pending_count = pending;

    p = text;
    while (out && (p = strstr(p, "path=")) != NULL) {
        unsigned int alloc_id = 0, gem_id = 0, vlan_id = 0, pbit = 0, mcast = 0;
        int fields;

        p += 5;
        if (out->count >= PON_MAX_DATAPATHS)
            break;
        fields = sscanf(p, "%u:%u:%u:%x:%u", &alloc_id, &gem_id, &vlan_id, &pbit, &mcast);
        if (fields < 4)
            continue;
        if (fields == 4)
            mcast = 0;
        out->entries[out->count].alloc_id = (uint16_t)alloc_id;
        out->entries[out->count].gem_id = (uint16_t)gem_id;
        out->entries[out->count].vlan_id = (uint16_t)vlan_id;
        out->entries[out->count].pbit_mask = (uint8_t)pbit;
        out->entries[out->count].multicast = (mcast != 0);
        out->count++;
    }
    return 0;
}

int pon_datapath_format_replace(const pon_datapath_spec_t *spec, char *buf, size_t cap)
{
    size_t pos = 0;
    size_t i;

    if (!spec || !buf || cap < 8)
        return -EINVAL;
    if (spec->count == 0) {
        snprintf(buf, cap, "clear\n");
        return 0;
    }
    if (spec->count > PON_MAX_DATAPATHS)
        return -EINVAL;

    pos = (size_t)snprintf(buf, cap, "replace");
    for (i = 0; i < spec->count; i++) {
        const pon_datapath_entry_t *e = &spec->entries[i];
        int n;

        if ((!e->multicast && e->alloc_id > 0x3FFFu) ||
            (e->multicast && e->alloc_id != PON_ALLOC_ID_MULTICAST) ||
            (e->vlan_id > 4094u && e->vlan_id != PON_VLAN_ANY) ||
            e->pbit_mask == 0) {
            return -EINVAL;
        }
        n = snprintf(buf + pos, cap - pos, " %u:%u:%u:%02x:%u",
                     (unsigned int)e->alloc_id,
                     (unsigned int)e->gem_id,
                     (unsigned int)e->vlan_id,
                     (unsigned int)e->pbit_mask,
                     e->multicast ? 1u : 0u);
        if (n < 0 || (size_t)n >= cap - pos)
            return -ENOSPC;
        pos += (size_t)n;
    }
    if (pos + 2 > cap)
        return -ENOSPC;
    buf[pos++] = '\n';
    buf[pos] = '\0';
    return 0;
}

static void strip_opt_quotes(char *s)
{
    size_t len = strlen(s);

    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r'))
        s[--len] = '\0';
    if (len >= 2 && ((s[0] == '"' && s[len - 1] == '"') ||
                     (s[0] == '\'' && s[len - 1] == '\''))) {
        memmove(s, s + 1, len - 2);
        s[len - 2] = '\0';
    }
}

void pon_read_os_release_version(char *out, size_t cap)
{
    FILE *fp;
    char line[256];
    char id[32] = "";
    char ver[32] = "";

    if (!out || cap == 0)
        return;
    out[0] = '\0';
    fp = fopen("/etc/os-release", "r");
    if (!fp)
        return;
    while (fgets(line, sizeof(line), fp) != NULL) {
        if (strncmp(line, "ID=", 3) == 0) {
            snprintf(id, sizeof(id), "%.31s", line + 3);
            strip_opt_quotes(id);
        } else if (strncmp(line, "VERSION_ID=", 11) == 0) {
            snprintf(ver, sizeof(ver), "%.31s", line + 11);
            strip_opt_quotes(ver);
        }
    }
    fclose(fp);
    if (id[0] && ver[0])
        snprintf(out, cap, "%s-%s", id, ver);
    else if (ver[0])
        snprintf(out, cap, "%s", ver);
    else if (id[0])
        snprintf(out, cap, "%s", id);
}

void pon_read_dt_identity(char *model_out, size_t model_cap, uint8_t chipset_id[8])
{
    FILE *fp;

    if (model_out && model_cap > 0) {
        model_out[0] = '\0';
        fp = fopen("/sys/firmware/devicetree/base/model", "rb");
        if (fp) {
            size_t n = fread(model_out, 1, model_cap - 1, fp);
            fclose(fp);
            while (n > 0 && (model_out[n - 1] == '\0' || model_out[n - 1] == '\n' ||
                             model_out[n - 1] == '\r' || model_out[n - 1] == ' ')) {
                n--;
            }
            model_out[n] = '\0';
        }
    }

    if (chipset_id) {
        uint8_t compat[512];
        memset(chipset_id, 0, 8);
        fp = fopen("/sys/firmware/devicetree/base/compatible", "rb");
        if (fp) {
            size_t n = fread(compat, 1, sizeof(compat) - 1, fp);
            size_t off = 0;
            fclose(fp);
            compat[n] = '\0';
            while (off < n) {
                const char *entry = (const char *)(compat + off);
                size_t elen = strlen(entry);
                if (strcmp(entry, "airoha,en7581") == 0 ||
                    strcmp(entry, "airoha,an7581") == 0) {
                    chipset_id[2] = 0x75u;
                    chipset_id[3] = 0x81u;
                    break;
                }
                off += elen + 1;
            }
        }
    }
}

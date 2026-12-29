/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L

#include "pon/buf.h"
#include "pon/config.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static void set_err(char *err, size_t err_cap, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static void set_err(char *err, size_t err_cap, const char *fmt, ...)
{
    va_list ap;

    if (!err || err_cap == 0)
        return;
    va_start(ap, fmt);
    vsnprintf(err, err_cap, fmt, ap);
    va_end(ap);
}

static char *trim_inplace(char *s)
{
    size_t len;

    while (*s && isspace((unsigned char)*s))
        s++;
    len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1]))
        s[--len] = '\0';
    return s;
}

static int parse_bool(const char *val, bool *out)
{
    if (strcasecmp(val, "1") == 0 || strcasecmp(val, "true") == 0 ||
        strcasecmp(val, "yes") == 0 || strcasecmp(val, "on") == 0) {
        *out = true;
        return 0;
    }
    if (strcasecmp(val, "0") == 0 || strcasecmp(val, "false") == 0 ||
        strcasecmp(val, "no") == 0 || strcasecmp(val, "off") == 0) {
        *out = false;
        return 0;
    }
    return -EINVAL;
}

static int parse_u32(const char *val, uint32_t *out)
{
    char *end = NULL;
    unsigned long v;

    if (!*val)
        return -EINVAL;
    errno = 0;
    v = strtoul(val, &end, 0);
    if (errno != 0 || !end || *end != '\0' || v > UINT32_MAX)
        return -EINVAL;
    *out = (uint32_t)v;
    return 0;
}

static int parse_u8(const char *val, uint8_t *out)
{
    uint32_t v = 0;

    if (parse_u32(val, &v) != 0 || v > 0xFFu)
        return -EINVAL;
    *out = (uint8_t)v;
    return 0;
}

static int parse_exact_hex(const char *val, uint8_t *out, size_t expected_len)
{
    const char *p = val;
    int decoded;

    if (strncmp(p, "0x", 2) == 0 || strncmp(p, "0X", 2) == 0)
        p += 2;
    if (strlen(p) != expected_len * 2u)
        return -EINVAL;
    decoded = pon_hex_decode(p, out, expected_len);
    return (decoded == (int)expected_len) ? 0 : -EINVAL;
}

static int parse_ctc_versions(const char *val, uint8_t out[8], size_t *out_len)
{
    char buf[256];
    char *p;
    size_t count = 0;

    if (strlen(val) >= sizeof(buf))
        return -EINVAL;
    memcpy(buf, val, strlen(val) + 1);

    p = buf;
    while (*p) {
        char *tok;
        char *end = NULL;
        unsigned long v;
        size_t i;
        bool dup = false;

        while (*p && (isspace((unsigned char)*p) || *p == ','))
            p++;
        if (!*p)
            break;
        tok = p;
        while (*p && !isspace((unsigned char)*p) && *p != ',')
            p++;
        if (*p)
            *p++ = '\0';
        if (strncmp(tok, "0x", 2) == 0 || strncmp(tok, "0X", 2) == 0)
            tok += 2;
        if (!*tok)
            return -EINVAL;
        errno = 0;
        v = strtoul(tok, &end, 16);
        if (errno != 0 || !end || *end != '\0' || v > 0xFFu)
            return -EINVAL;
        for (i = 0; i < count; i++) {
            if (out[i] == (uint8_t)v) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            if (count >= 8)
                return -ENOSPC;
            out[count++] = (uint8_t)v;
        }
    }

    *out_len = count;
    return 0;
}

static void copy_cstr(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);

    if (cap == 0)
        return;
    if (n >= cap)
        n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void copy_bytes_field(uint8_t *dst, size_t cap, size_t *out_len, const char *src)
{
    size_t n = strlen(src);

    if (n > cap)
        n = cap;
    memset(dst, 0, cap);
    if (n > 0)
        memcpy(dst, src, n);
    *out_len = n;
}

static int strip_quotes_and_comment(char *val, char **out_val)
{
    char *p = val;
    char quote = 0;
    size_t len;

    while (*p && isspace((unsigned char)*p))
        p++;
    if (*p == '"' || *p == '\'') {
        char *end;
        quote = *p++;
        end = strchr(p, quote);
        if (!end)
            return -EINVAL;
        *end = '\0';
        end++;
        while (*end && isspace((unsigned char)*end))
            end++;
        if (*end != '\0' && *end != '#' && *end != ';')
            return -EINVAL;
        *out_val = p;
        return 0;
    }

    for (char *c = p; *c; c++) {
        if (*c == '#' || *c == ';') {
            *c = '\0';
            break;
        }
    }
    len = strlen(p);
    while (len > 0 && isspace((unsigned char)p[len - 1]))
        p[--len] = '\0';
    *out_val = p;
    return 0;
}

static void init_defaults(pon_full_config_t *cfg, const char *line_name)
{
    memset(cfg, 0, sizeof(*cfg));
    copy_cstr(cfg->line.line_name, sizeof(cfg->line.line_name), line_name);
    cfg->line.dev_wait_timeout = 15;

    cfg->omci.omcc_version = 0xB0u;
    cfg->omci.alloc_id_timeout = 30;

    copy_cstr(cfg->oam.operator_mode, sizeof(cfg->oam.operator_mode), "ctc");
    cfg->oam.ctc_oui[0] = 0x11u;
    cfg->oam.ctc_oui[1] = 0x11u;
    cfg->oam.ctc_oui[2] = 0x11u;
    cfg->oam.ctc_versions[0] = 0x21u;
    cfg->oam.ctc_versions[1] = 0x30u;
    cfg->oam.ctc_versions_len = 2;
    cfg->oam.ge_ports = 1;
}

enum section_kind {
    SEC_NONE = 0,
    SEC_LINE,
    SEC_OMCI,
    SEC_OAM,
};

static int apply_line_kv(pon_line_config_t *line, const char *key, const char *val,
                         size_t lineno, char *err, size_t err_cap)
{
    if (strcmp(key, "device") == 0) {
        copy_cstr(line->device, sizeof(line->device), val);
    } else if (strcmp(key, "driver") == 0) {
        copy_cstr(line->driver, sizeof(line->driver), val);
    } else if (strcmp(key, "mode") == 0) {
        if (!*val) {
            line->mode_set = false;
            line->mode = PON_MODE_UNKNOWN;
        } else if (pon_line_mode_parse(val, &line->mode) == 0) {
            line->mode_set = true;
        } else {
            set_err(err, err_cap, "line %zu: invalid mode '%s'", lineno, val);
            return -EINVAL;
        }
    } else if (strcmp(key, "serial_number") == 0) {
        copy_cstr(line->serial_number, sizeof(line->serial_number), val);
    } else if (strcmp(key, "registration_id") == 0) {
        copy_cstr(line->registration_id, sizeof(line->registration_id), val);
    } else if (strcmp(key, "dev_wait_timeout") == 0) {
        if (*val && parse_u32(val, &line->dev_wait_timeout) != 0) {
            set_err(err, err_cap, "line %zu: invalid dev_wait_timeout '%s'", lineno, val);
            return -EINVAL;
        }
    }
    return 0;
}

static int apply_omci_kv(pon_omci_config_t *omci, const char *key, const char *val,
                         size_t lineno, char *err, size_t err_cap)
{
    if (strcmp(key, "device") == 0) {
        copy_cstr(omci->device, sizeof(omci->device), val);
    } else if (strcmp(key, "omcc_version") == 0) {
        if (*val && parse_u8(val, &omci->omcc_version) != 0) {
            set_err(err, err_cap, "line %zu: invalid omcc_version '%s'", lineno, val);
            return -EINVAL;
        }
    } else if (strcmp(key, "alcl_hgu") == 0) {
        if (*val && parse_bool(val, &omci->alcl_hgu) != 0) {
            set_err(err, err_cap, "line %zu: invalid alcl_hgu '%s'", lineno, val);
            return -EINVAL;
        }
    } else if (strcmp(key, "disable_enhanced_security") == 0) {
        if (*val && parse_bool(val, &omci->disable_enhanced_security) != 0) {
            set_err(err, err_cap, "line %zu: invalid disable_enhanced_security '%s'", lineno, val);
            return -EINVAL;
        }
    } else if (strcmp(key, "alloc_id_timeout") == 0) {
        if (*val && parse_u32(val, &omci->alloc_id_timeout) != 0) {
            set_err(err, err_cap, "line %zu: invalid alloc_id_timeout '%s'", lineno, val);
            return -EINVAL;
        }
    } else if (strcmp(key, "vendor_id") == 0) {
        if (*val)
            copy_bytes_field(omci->vendor_id, sizeof(omci->vendor_id), &omci->vendor_id_len, val);
    } else if (strcmp(key, "equipment_id") == 0) {
        if (*val)
            copy_bytes_field(omci->equipment_id, sizeof(omci->equipment_id), &omci->equipment_id_len, val);
    } else if (strcmp(key, "hw_version") == 0 || strcmp(key, "hardware_version") == 0) {
        if (*val)
            copy_bytes_field(omci->hw_version, sizeof(omci->hw_version), &omci->hw_version_len, val);
    } else if (strcmp(key, "sw_version") == 0 || strcmp(key, "software_version") == 0) {
        if (*val)
            copy_bytes_field(omci->sw_version, sizeof(omci->sw_version), &omci->sw_version_len, val);
    } else if (strcmp(key, "operator_id") == 0) {
        if (*val)
            copy_bytes_field(omci->operator_id, sizeof(omci->operator_id), &omci->operator_id_len, val);
    } else if (strcmp(key, "loid") == 0) {
        if (*val)
            copy_bytes_field(omci->loid, sizeof(omci->loid), &omci->loid_len, val);
    } else if (strcmp(key, "loid_password") == 0) {
        if (*val)
            copy_bytes_field(omci->loid_password, sizeof(omci->loid_password), &omci->loid_password_len, val);
    } else if (strcmp(key, "serial_number") == 0) {
        if (*val)
            copy_bytes_field(omci->serial_number, sizeof(omci->serial_number), &omci->serial_number_len, val);
    }
    return 0;
}

typedef struct {
    char ctc_oui[64];
    char ctc_versions[128];
    bool has_ctc_oui;
    bool has_ctc_versions;
    size_t ctc_oui_line;
    size_t ctc_versions_line;
} oam_deferred_t;

static int apply_oam_kv(pon_oam_config_t *oam, oam_deferred_t *def,
                        const char *key, const char *val,
                        size_t lineno, char *err, size_t err_cap)
{
    if (strcmp(key, "device") == 0) {
        copy_cstr(oam->device, sizeof(oam->device), val);
    } else if (strcmp(key, "operator") == 0 || strcmp(key, "operator_mode") == 0) {
        if (*val)
            copy_cstr(oam->operator_mode, sizeof(oam->operator_mode), val);
    } else if (strcmp(key, "ctc_oui") == 0) {
        if (*val) {
            copy_cstr(def->ctc_oui, sizeof(def->ctc_oui), val);
            def->has_ctc_oui = true;
            def->ctc_oui_line = lineno;
        }
    } else if (strcmp(key, "ctc_versions") == 0) {
        if (*val) {
            copy_cstr(def->ctc_versions, sizeof(def->ctc_versions), val);
            def->has_ctc_versions = true;
            def->ctc_versions_line = lineno;
        }
    } else if (strcmp(key, "vendor_id") == 0) {
        if (*val)
            copy_bytes_field(oam->vendor_id, sizeof(oam->vendor_id), &oam->vendor_id_len, val);
    } else if (strcmp(key, "model") == 0) {
        if (*val)
            copy_bytes_field(oam->model, sizeof(oam->model), &oam->model_len, val);
    } else if (strcmp(key, "equipment_id") == 0) {
        if (*val)
            copy_bytes_field(oam->equipment_id, sizeof(oam->equipment_id), &oam->equipment_id_len, val);
    } else if (strcmp(key, "hw_version") == 0 || strcmp(key, "hardware_version") == 0) {
        if (*val)
            copy_bytes_field(oam->hw_version, sizeof(oam->hw_version), &oam->hw_version_len, val);
    } else if (strcmp(key, "sw_version") == 0 || strcmp(key, "software_version") == 0) {
        if (*val)
            copy_bytes_field(oam->sw_version, sizeof(oam->sw_version), &oam->sw_version_len, val);
    } else if (strcmp(key, "fw_version") == 0 || strcmp(key, "firmware_version") == 0) {
        if (*val)
            copy_bytes_field(oam->fw_version, sizeof(oam->fw_version), &oam->fw_version_len, val);
    } else if (strcmp(key, "chipset_id") == 0) {
        if (*val) {
            if (parse_exact_hex(val, oam->chipset_id, sizeof(oam->chipset_id)) != 0) {
                set_err(err, err_cap, "line %zu: chipset_id must be 16 hex digits", lineno);
                return -EINVAL;
            }
            oam->chipset_id_set = true;
        }
    } else if (strcmp(key, "loid") == 0) {
        if (*val)
            copy_bytes_field(oam->loid, sizeof(oam->loid), &oam->loid_len, val);
    } else if (strcmp(key, "loid_password") == 0) {
        if (*val)
            copy_bytes_field(oam->loid_password, sizeof(oam->loid_password), &oam->loid_password_len, val);
    } else if (strcmp(key, "region_code") == 0) {
        if (*val)
            copy_bytes_field(oam->region_code, sizeof(oam->region_code), &oam->region_code_len, val);
    } else if (strcmp(key, "auth_info") == 0) {
        if (*val && parse_exact_hex(val, oam->auth_info, sizeof(oam->auth_info)) != 0) {
            set_err(err, err_cap, "line %zu: auth_info must be 20 hex digits", lineno);
            return -EINVAL;
        }
    } else if (strcmp(key, "identity_block") == 0) {
        if (*val) {
            if (parse_exact_hex(val, oam->identity_block, sizeof(oam->identity_block)) != 0) {
                set_err(err, err_cap, "line %zu: identity_block must be 108 hex digits", lineno);
                return -EINVAL;
            }
            oam->identity_block_set = true;
        }
    } else if (strcmp(key, "ge_ports") == 0) {
        if (*val && parse_u8(val, &oam->ge_ports) != 0) {
            set_err(err, err_cap, "line %zu: invalid ge_ports '%s'", lineno, val);
            return -EINVAL;
        }
    } else if (strcmp(key, "force_service_ready") == 0) {
        if (*val && parse_bool(val, &oam->force_service_ready) != 0) {
            set_err(err, err_cap, "line %zu: invalid force_service_ready '%s'", lineno, val);
            return -EINVAL;
        }
    } else if (strcmp(key, "huawei_compat") == 0) {
        if (*val && parse_bool(val, &oam->huawei_compat) != 0) {
            set_err(err, err_cap, "line %zu: invalid huawei_compat '%s'", lineno, val);
            return -EINVAL;
        }
    }
    return 0;
}

int pon_config_parse_str(const char *ini_text, const char *line_name,
                         pon_full_config_t *out, char *err, size_t err_cap)
{
    enum section_kind sec = SEC_NONE;
    bool found_line = false;
    oam_deferred_t oam_def;
    char target_line[64], target_omci[64], target_oam[64];
    const char *cursor;
    size_t lineno = 0;

    if (err && err_cap > 0)
        err[0] = '\0';
    if (!ini_text || !line_name || !*line_name || !out) {
        set_err(err, err_cap, "invalid arguments to pon_config_parse_str");
        return -EINVAL;
    }

    init_defaults(out, line_name);
    memset(&oam_def, 0, sizeof(oam_def));
    snprintf(target_line, sizeof(target_line), "line.%s", line_name);
    snprintf(target_omci, sizeof(target_omci), "omci.%s", line_name);
    snprintf(target_oam, sizeof(target_oam), "oam.%s", line_name);

    cursor = ini_text;
    while (*cursor) {
        char line_buf[512];
        const char *nl = strchr(cursor, '\n');
        size_t len = nl ? (size_t)(nl - cursor) : strlen(cursor);
        char *trimmed;

        lineno++;
        if (len >= sizeof(line_buf)) {
            set_err(err, err_cap, "line %zu: line too long", lineno);
            return -EINVAL;
        }
        memcpy(line_buf, cursor, len);
        line_buf[len] = '\0';
        cursor = nl ? (nl + 1) : (cursor + len);

        if (len > 0 && line_buf[len - 1] == '\r')
            line_buf[len - 1] = '\0';
        trimmed = trim_inplace(line_buf);
        if (!*trimmed || *trimmed == '#' || *trimmed == ';')
            continue;

        if (*trimmed == '[') {
            char *close = strchr(trimmed + 1, ']');
            char *sec_name;
            char *rest;

            if (!close) {
                set_err(err, err_cap, "line %zu: unterminated section header", lineno);
                return -EINVAL;
            }
            *close = '\0';
            rest = trim_inplace(close + 1);
            if (*rest && *rest != '#' && *rest != ';') {
                set_err(err, err_cap, "line %zu: trailing text after section header", lineno);
                return -EINVAL;
            }
            sec_name = trim_inplace(trimmed + 1);
            if (strcmp(sec_name, target_line) == 0) {
                sec = SEC_LINE;
                found_line = true;
            } else if (strcmp(sec_name, target_omci) == 0) {
                sec = SEC_OMCI;
            } else if (strcmp(sec_name, target_oam) == 0) {
                sec = SEC_OAM;
            } else {
                sec = SEC_NONE;
            }
            continue;
        }

        if (sec != SEC_NONE) {
            char *eq = strchr(trimmed, '=');
            char *key;
            char *val = NULL;
            int rc;

            if (!eq) {
                set_err(err, err_cap, "line %zu: expected key = value", lineno);
                return -EINVAL;
            }
            *eq = '\0';
            key = trim_inplace(trimmed);
            if (!*key) {
                set_err(err, err_cap, "line %zu: empty key", lineno);
                return -EINVAL;
            }
            if (strip_quotes_and_comment(eq + 1, &val) != 0) {
                set_err(err, err_cap, "line %zu: malformed value for '%s'", lineno, key);
                return -EINVAL;
            }
            if (sec == SEC_LINE)
                rc = apply_line_kv(&out->line, key, val, lineno, err, err_cap);
            else if (sec == SEC_OMCI)
                rc = apply_omci_kv(&out->omci, key, val, lineno, err, err_cap);
            else
                rc = apply_oam_kv(&out->oam, &oam_def, key, val, lineno, err, err_cap);
            if (rc != 0)
                return rc;
        }
    }

    if (!found_line) {
        set_err(err, err_cap, "section [line.%s] not found", line_name);
        return -ENOENT;
    }

    if (strcmp(out->oam.operator_mode, "ieee") != 0 &&
        strcmp(out->oam.operator_mode, "ctc") != 0) {
        set_err(err, err_cap, "oam operator must be 'ieee' or 'ctc', got '%s'",
                out->oam.operator_mode);
        return -EINVAL;
    }

    if (strcmp(out->oam.operator_mode, "ctc") == 0) {
        if (oam_def.has_ctc_oui &&
            parse_exact_hex(oam_def.ctc_oui, out->oam.ctc_oui, sizeof(out->oam.ctc_oui)) != 0) {
            set_err(err, err_cap, "line %zu: ctc_oui must be 6 hex digits", oam_def.ctc_oui_line);
            return -EINVAL;
        }
        if (oam_def.has_ctc_versions) {
            if (parse_ctc_versions(oam_def.ctc_versions, out->oam.ctc_versions,
                                   &out->oam.ctc_versions_len) != 0 ||
                out->oam.ctc_versions_len == 0) {
                set_err(err, err_cap, "line %zu: invalid ctc_versions '%s'",
                        oam_def.ctc_versions_line, oam_def.ctc_versions);
                return -EINVAL;
            }
        }
    }

    return 0;
}

int pon_config_load_file(const char *path, const char *line_name,
                         pon_full_config_t *out, char *err, size_t err_cap)
{
    FILE *fp;
    long sz;
    char *buf;
    size_t nread;
    int rc;

    if (err && err_cap > 0)
        err[0] = '\0';
    if (!path) {
        set_err(err, err_cap, "config path is NULL");
        return -EINVAL;
    }

    fp = fopen(path, "rb");
    if (!fp) {
        int e = errno;
        set_err(err, err_cap, "cannot open %s: %s", path, strerror(e));
        return -e;
    }
    if (fseek(fp, 0, SEEK_END) != 0 || (sz = ftell(fp)) < 0 || fseek(fp, 0, SEEK_SET) != 0) {
        int e = errno ? errno : EIO;
        fclose(fp);
        set_err(err, err_cap, "cannot read %s: %s", path, strerror(e));
        return -e;
    }
    if (sz > 1024 * 1024) {
        fclose(fp);
        set_err(err, err_cap, "config file %s exceeds 1 MiB", path);
        return -EFBIG;
    }
    buf = malloc((size_t)sz + 1u);
    if (!buf) {
        fclose(fp);
        set_err(err, err_cap, "out of memory reading %s", path);
        return -ENOMEM;
    }
    nread = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[nread] = '\0';

    rc = pon_config_parse_str(buf, line_name, out, err, err_cap);
    free(buf);
    return rc;
}

static bool serial_vendor_is_alnum_upper(const uint8_t sn[8])
{
    int i;

    for (i = 0; i < 4; i++) {
        uint8_t c = sn[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
            return false;
    }
    return true;
}

static size_t sanitize_model_token(const char *src, char *dst, size_t cap)
{
    size_t out = 0;
    bool need_dash = false;

    if (!src || cap == 0)
        return 0;
    while (*src && out + 1 < cap) {
        unsigned char c = (unsigned char)*src++;
        if (isalnum(c) || c == '.' || c == '_' || c == '-') {
            if (need_dash && out > 0 && dst[out - 1] != '-' && c != '-') {
                dst[out++] = '-';
                if (out + 1 >= cap)
                    break;
            }
            dst[out++] = (char)c;
            need_dash = false;
        } else {
            if (out > 0)
                need_dash = true;
        }
    }
    while (out > 0 && dst[out - 1] == '-')
        out--;
    dst[out] = '\0';
    return out;
}

static void set_bytes_if_empty(uint8_t *dst, size_t cap, size_t *len, const uint8_t *src, size_t src_len)
{
    if (*len > 0 || src_len == 0)
        return;
    if (src_len > cap)
        src_len = cap;
    memcpy(dst, src, src_len);
    *len = src_len;
}

static void set_str_if_empty(uint8_t *dst, size_t cap, size_t *len, const char *src)
{
    if (!src || !*src)
        return;
    set_bytes_if_empty(dst, cap, len, (const uint8_t *)src, strlen(src));
}

void pon_config_resolve_defaults(pon_full_config_t *cfg, const pon_hw_identity_t *hw)
{
    static const uint8_t fallback_vendor[4] = {'D', 'R', 'O', 'S'};
    const uint8_t *vendor_def = fallback_vendor;
    char model_tok[64];
    const char *os_ver;
    size_t model_len = 0;
    bool chipset_nonzero = false;

    if (!cfg)
        return;

    if (hw && hw->has_active_serial && serial_vendor_is_alnum_upper(hw->active_serial))
        vendor_def = hw->active_serial;

    model_tok[0] = '\0';
    if (hw && hw->dt_model[0])
        model_len = sanitize_model_token(hw->dt_model, model_tok, sizeof(model_tok));
    os_ver = (hw && hw->os_version[0]) ? hw->os_version : "DROS";

    set_bytes_if_empty(cfg->omci.vendor_id, sizeof(cfg->omci.vendor_id),
                       &cfg->omci.vendor_id_len, vendor_def, 4);
    set_str_if_empty(cfg->omci.equipment_id, sizeof(cfg->omci.equipment_id),
                     &cfg->omci.equipment_id_len, model_len ? model_tok : "DROS-ONU");
    set_str_if_empty(cfg->omci.hw_version, sizeof(cfg->omci.hw_version),
                     &cfg->omci.hw_version_len, model_len ? model_tok : "DROS");
    set_str_if_empty(cfg->omci.sw_version, sizeof(cfg->omci.sw_version),
                     &cfg->omci.sw_version_len, os_ver);
    set_str_if_empty(cfg->omci.operator_id, sizeof(cfg->omci.operator_id),
                     &cfg->omci.operator_id_len, "CTC");

    set_bytes_if_empty(cfg->oam.vendor_id, sizeof(cfg->oam.vendor_id),
                       &cfg->oam.vendor_id_len, vendor_def, 4);
    set_str_if_empty(cfg->oam.model, sizeof(cfg->oam.model),
                     &cfg->oam.model_len, model_len ? model_tok : "DROS");
    set_str_if_empty(cfg->oam.equipment_id, sizeof(cfg->oam.equipment_id),
                     &cfg->oam.equipment_id_len, model_len ? model_tok : "DROS-ONU");
    set_str_if_empty(cfg->oam.hw_version, sizeof(cfg->oam.hw_version),
                     &cfg->oam.hw_version_len, model_len ? model_tok : "DROS");
    set_str_if_empty(cfg->oam.sw_version, sizeof(cfg->oam.sw_version),
                     &cfg->oam.sw_version_len, os_ver);
    set_str_if_empty(cfg->oam.fw_version, sizeof(cfg->oam.fw_version),
                     &cfg->oam.fw_version_len, os_ver);

    if (!cfg->oam.chipset_id_set && hw) {
        size_t i;
        memcpy(cfg->oam.chipset_id, hw->chipset_id, sizeof(cfg->oam.chipset_id));
        for (i = 0; i < sizeof(hw->chipset_id); i++) {
            if (hw->chipset_id[i] != 0)
                chipset_nonzero = true;
        }
        if (chipset_nonzero)
            cfg->oam.chipset_id_set = true;
    }

    if (hw && hw->has_active_serial) {
        if (!cfg->oam.has_active_serial) {
            memcpy(cfg->oam.active_serial, hw->active_serial, 8);
            cfg->oam.has_active_serial = true;
        }
        if (cfg->omci.serial_number_len == 0) {
            memcpy(cfg->omci.serial_number, hw->active_serial, 8);
            cfg->omci.serial_number_len = 8;
        }
    }
}

void pon_omci_encode_onu_serial(const pon_omci_config_t *cfg, uint8_t out_sn[8])
{
    char text[64];
    const char *p;

    if (!out_sn)
        return;
    memset(out_sn, 0, 8);
    if (!cfg)
        return;

    if (cfg->serial_number_len == 8) {
        memcpy(out_sn, cfg->serial_number, 8);
        return;
    }

    if (cfg->serial_number_len > 0 && cfg->serial_number_len < sizeof(text)) {
        char *trimmed;
        size_t tlen;

        memcpy(text, cfg->serial_number, cfg->serial_number_len);
        text[cfg->serial_number_len] = '\0';
        trimmed = trim_inplace(text);
        p = trimmed;
        if (strncmp(p, "hex:", 4) == 0)
            p += 4;
        if (strlen(p) == 16 && pon_hex_decode(p, out_sn, 8) == 8)
            return;
        tlen = strlen(trimmed);
        if (tlen == 12) {
            bool ascii = true;
            size_t i;
            for (i = 0; i < 12; i++) {
                if ((unsigned char)trimmed[i] >= 0x80u) {
                    ascii = false;
                    break;
                }
            }
            if (ascii && pon_hex_decode(trimmed + 4, out_sn + 4, 4) == 4) {
                memcpy(out_sn, trimmed, 4);
                return;
            }
        }
    }

    pon_fixed_width_left(cfg->vendor_id, cfg->vendor_id_len, out_sn, 4);
    memset(out_sn + 4, 0, 4);
}

void pon_oam_encode_onu_serial(const pon_oam_config_t *cfg, const uint8_t source_mac[6], uint8_t out_sn[8])
{
    if (!out_sn)
        return;
    memset(out_sn, 0, 8);
    if (!cfg)
        return;
    if (cfg->has_active_serial) {
        memcpy(out_sn, cfg->active_serial, 8);
        return;
    }
    pon_fixed_width_left(cfg->vendor_id, cfg->vendor_id_len, out_sn, 4);
    if (source_mac)
        memcpy(out_sn + 4, source_mac + 2, 4);
}

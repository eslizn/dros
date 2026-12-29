/* SPDX-License-Identifier: GPL-2.0-only */
#include "pon/datapath.h"

#include <errno.h>
#include <string.h>

const char *pon_line_mode_name(pon_line_mode_t mode)
{
    switch (mode) {
    case PON_MODE_GPON:
        return "gpon";
    case PON_MODE_XGPON:
        return "xgpon";
    case PON_MODE_XGSPON:
        return "xgspon";
    case PON_MODE_EPON_1G:
        return "epon-1g";
    case PON_MODE_EPON_10G_1G:
        return "epon-10g-1g";
    case PON_MODE_EPON_10G_10G:
        return "epon-10g-10g";
    case PON_MODE_UNKNOWN:
    default:
        return "unknown";
    }
}

int pon_line_mode_parse(const char *name, pon_line_mode_t *out)
{
    pon_line_mode_t m;

    if (!name || !out)
        return -EINVAL;
    if (strcmp(name, "gpon") == 0)
        m = PON_MODE_GPON;
    else if (strcmp(name, "xgpon") == 0)
        m = PON_MODE_XGPON;
    else if (strcmp(name, "xgspon") == 0)
        m = PON_MODE_XGSPON;
    else if (strcmp(name, "epon-1g") == 0)
        m = PON_MODE_EPON_1G;
    else if (strcmp(name, "epon-10g-1g") == 0)
        m = PON_MODE_EPON_10G_1G;
    else if (strcmp(name, "epon-10g-10g") == 0)
        m = PON_MODE_EPON_10G_10G;
    else
        return -EINVAL;

    *out = m;
    return 0;
}

bool pon_line_mode_is_epon(pon_line_mode_t mode)
{
    return mode == PON_MODE_EPON_1G ||
           mode == PON_MODE_EPON_10G_1G ||
           mode == PON_MODE_EPON_10G_10G;
}

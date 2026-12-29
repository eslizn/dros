/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PON_DATAPATH_H
#define PON_DATAPATH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PON_VLAN_ANY 0xFFFFu
#define PON_ALLOC_ID_MULTICAST 0xFFFFu
#define PON_MAX_DATAPATHS 64

typedef enum {
    PON_MODE_UNKNOWN = 0,
    PON_MODE_GPON = 1,
    PON_MODE_XGPON = 2,
    PON_MODE_XGSPON = 3,
    PON_MODE_EPON_1G = 4,
    PON_MODE_EPON_10G_1G = 5,
    PON_MODE_EPON_10G_10G = 6,
} pon_line_mode_t;

const char *pon_line_mode_name(pon_line_mode_t mode);
int pon_line_mode_parse(const char *name, pon_line_mode_t *out);
bool pon_line_mode_is_epon(pon_line_mode_t mode);

typedef struct {
    uint16_t alloc_id;
    uint16_t gem_id;
    uint16_t vlan_id;
    uint8_t pbit_mask;
    bool multicast;
} pon_datapath_entry_t;

typedef struct {
    size_t count;
    pon_datapath_entry_t entries[PON_MAX_DATAPATHS];
} pon_datapath_spec_t;

#endif

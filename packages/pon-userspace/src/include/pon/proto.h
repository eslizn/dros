/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PON_PROTO_H
#define PON_PROTO_H

#include <stddef.h>
#include <stdint.h>
#include "pon/config.h"
#include "pon/hal.h"

typedef struct pon_omci_agent pon_omci_agent_t;
typedef struct pon_oam_agent pon_oam_agent_t;

pon_omci_agent_t *pon_omci_agent_create(
    const char *ctrl_ifname,
    const pon_omci_config_t *cfg,
    const pon_hal_ops_t *hal,
    pon_hal_ctx_t *hal_ctx
);
void pon_omci_agent_destroy(pon_omci_agent_t *agent);
int pon_omci_agent_handle_frame(
    pon_omci_agent_t *agent,
    const uint8_t *rx_buf,
    size_t rx_len,
    uint8_t *tx_buf,
    size_t tx_cap,
    size_t *tx_len,
    uint8_t *avc_buf,
    size_t avc_cap,
    size_t *avc_len
);
void pon_omci_agent_on_line_down(pon_omci_agent_t *agent);
void pon_omci_agent_tick(pon_omci_agent_t *agent);
int pon_omci_agent_next_timeout_ms(const pon_omci_agent_t *agent);
int pon_omci_agent_ipc_handle(void *agent_ptr, const char *cmd_line, char *resp_buf, size_t resp_cap);

pon_oam_agent_t *pon_oam_agent_create(
    const char *ctrl_ifname,
    const uint8_t source_mac[6],
    const pon_oam_config_t *cfg,
    const pon_hal_ops_t *hal,
    pon_hal_ctx_t *hal_ctx
);
void pon_oam_agent_destroy(pon_oam_agent_t *agent);
int pon_oam_agent_handle_frame(
    pon_oam_agent_t *agent,
    const uint8_t *rx_buf,
    size_t rx_len,
    uint8_t *tx_buf,
    size_t tx_cap,
    size_t *tx_len
);
void pon_oam_agent_on_line_down(pon_oam_agent_t *agent);
int pon_oam_agent_ipc_handle(void *agent_ptr, const char *cmd_line, char *resp_buf, size_t resp_cap);

#endif

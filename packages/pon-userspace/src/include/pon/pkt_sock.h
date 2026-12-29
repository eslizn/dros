/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PON_PKT_SOCK_H
#define PON_PKT_SOCK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int fd;
    int ifindex;
    char ifname[32];
} pon_pkt_sock_t;

int pon_pkt_sock_open(pon_pkt_sock_t *sock, const char *ifname);
void pon_pkt_sock_close(pon_pkt_sock_t *sock);
bool pon_pkt_sock_if_present(const pon_pkt_sock_t *sock);
bool pon_err_is_line_down(int err);
/* Returns received byte count, 0 if packet was outgoing/ignored, or negative -errno. */
int pon_pkt_sock_recv(const pon_pkt_sock_t *sock, uint8_t *buf, size_t cap, uint8_t *pkt_type);
int pon_pkt_sock_send(const pon_pkt_sock_t *sock, const uint8_t *frame, size_t len);

int pon_netdev_is_up(const char *ifname, bool *is_up);
int pon_netdev_set_up(const char *ifname, bool up);
int pon_netdev_exists(const char *ifname);
int pon_netdev_ifindex(const char *ifname, unsigned int *out_index);
int pon_netdev_read_mac(const char *ifname, uint8_t out_mac[6]);
int pon_ctrl_parent_netdev(const char *ctrl_ifname, char *parent_out, size_t cap);
int pon_ctrl_parent_mac(const char *ctrl_ifname, uint8_t out_mac[6]);
int pon_discover_pon_devices(char names[][32], size_t max_names);
int pon_associated_controls(const char *pon_dev, char names[][32], size_t max_names);

#endif

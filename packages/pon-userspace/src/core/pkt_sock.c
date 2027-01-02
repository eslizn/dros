/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "pon/pkt_sock.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef PACKET_IGNORE_OUTGOING
#define PACKET_IGNORE_OUTGOING 23
#endif

static int read_sysfs_trimmed(const char *path, char *buf, size_t cap)
{
    FILE *fp;
    size_t n;

    if (!path || !buf || cap == 0)
        return -EINVAL;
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

bool pon_err_is_line_down(int err)
{
    int e = (err < 0) ? -err : err;
    return e == ENETDOWN || e == ENXIO;
}

int pon_pkt_sock_open(pon_pkt_sock_t *sock, const char *ifname)
{
    unsigned int idx;
    struct sockaddr_ll addr;
    int fd;
    int enabled = 1;

    if (!sock || !ifname || !*ifname)
        return -EINVAL;
    memset(sock, 0, sizeof(*sock));
    sock->fd = -1;

    idx = if_nametoindex(ifname);
    if (idx == 0)
        return -(errno ? errno : ENODEV);

    fd = socket(AF_PACKET, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, htons(ETH_P_ALL));
    if (fd < 0)
        return -errno;

    memset(&addr, 0, sizeof(addr));
    addr.sll_family = AF_PACKET;
    addr.sll_protocol = htons(ETH_P_ALL);
    addr.sll_ifindex = (int)idx;

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        int e = errno;
        close(fd);
        return -e;
    }

    (void)setsockopt(fd, SOL_PACKET, PACKET_IGNORE_OUTGOING, &enabled, sizeof(enabled));

    sock->fd = fd;
    sock->ifindex = (int)idx;
    snprintf(sock->ifname, sizeof(sock->ifname), "%s", ifname);
    return 0;
}

void pon_pkt_sock_close(pon_pkt_sock_t *sock)
{
    if (!sock)
        return;
    if (sock->fd >= 0) {
        close(sock->fd);
        sock->fd = -1;
    }
}

bool pon_pkt_sock_if_present(const pon_pkt_sock_t *sock)
{
    unsigned int idx;

    if (!sock || !sock->ifname[0])
        return false;
    idx = if_nametoindex(sock->ifname);
    return idx != 0 && (int)idx == sock->ifindex;
}

int pon_pkt_sock_recv(const pon_pkt_sock_t *sock, uint8_t *buf, size_t cap, uint8_t *pkt_type)
{
    struct sockaddr_ll peer;
    socklen_t peer_len = sizeof(peer);
    ssize_t n;

    if (!sock || sock->fd < 0 || !buf || cap == 0)
        return -EINVAL;
    memset(&peer, 0, sizeof(peer));
    n = recvfrom(sock->fd, buf, cap, 0, (struct sockaddr *)&peer, &peer_len);
    if (n < 0)
        return -errno;
    if (pkt_type)
        *pkt_type = peer.sll_pkttype;
    if (peer.sll_pkttype == PACKET_OUTGOING)
        return 0;
    return (int)n;
}

int pon_pkt_sock_send(const pon_pkt_sock_t *sock, const uint8_t *frame, size_t len)
{
    struct sockaddr_ll addr;
    ssize_t n;

    if (!sock || sock->fd < 0 || (!frame && len > 0))
        return -EINVAL;
    memset(&addr, 0, sizeof(addr));
    addr.sll_family = AF_PACKET;
    addr.sll_protocol = htons(ETH_P_ALL);
    addr.sll_ifindex = sock->ifindex;

    n = sendto(sock->fd, frame, len, 0, (struct sockaddr *)&addr, sizeof(addr));
    if (n < 0)
        return -errno;
    if ((size_t)n != len)
        return -EIO;
    return 0;
}

static int netdev_ioctl_flags(const char *ifname, bool set, bool up, bool *is_up)
{
    struct ifreq ifr;
    int fd;

    if (!ifname || !*ifname || strlen(ifname) >= IFNAMSIZ)
        return -EINVAL;
    fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -errno;

    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);

    if (ioctl(fd, SIOCGIFFLAGS, &ifr) < 0) {
        int e = errno;
        close(fd);
        return -e;
    }

    if (set) {
        short next = ifr.ifr_flags;
        if (up)
            next |= IFF_UP;
        else
            next &= (short)~IFF_UP;
        if (next != ifr.ifr_flags) {
            ifr.ifr_flags = next;
            if (ioctl(fd, SIOCSIFFLAGS, &ifr) < 0) {
                int e = errno;
                close(fd);
                return -e;
            }
        }
    }

    if (is_up)
        *is_up = (ifr.ifr_flags & IFF_UP) != 0;
    close(fd);
    return 0;
}

int pon_netdev_is_up(const char *ifname, bool *is_up)
{
    return netdev_ioctl_flags(ifname, false, false, is_up);
}

int pon_netdev_set_up(const char *ifname, bool up)
{
    return netdev_ioctl_flags(ifname, true, up, NULL);
}

int pon_netdev_exists(const char *ifname)
{
    char path[128];
    struct stat st;

    if (!ifname || !*ifname)
        return 0;
    snprintf(path, sizeof(path), "/sys/class/net/%s", ifname);
    return stat(path, &st) == 0 ? 1 : 0;
}

int pon_netdev_ifindex(const char *ifname, unsigned int *out_index)
{
    char path[128];
    char buf[32];
    char *end = NULL;
    unsigned long idx;

    if (!ifname || !out_index)
        return -EINVAL;
    snprintf(path, sizeof(path), "/sys/class/net/%s/ifindex", ifname);
    if (read_sysfs_trimmed(path, buf, sizeof(buf)) == 0) {
        errno = 0;
        idx = strtoul(buf, &end, 10);
        if (errno == 0 && end && *end == '\0' && idx > 0) {
            *out_index = (unsigned int)idx;
            return 0;
        }
    }
    idx = if_nametoindex(ifname);
    if (idx == 0)
        return -(errno ? errno : ENODEV);
    *out_index = (unsigned int)idx;
    return 0;
}

int pon_netdev_read_mac(const char *ifname, uint8_t out_mac[6])
{
    char path[128];
    char buf[64];
    unsigned int m[6];
    int i;

    if (!ifname || !out_mac)
        return -EINVAL;
    snprintf(path, sizeof(path), "/sys/class/net/%s/address", ifname);
    if (read_sysfs_trimmed(path, buf, sizeof(buf)) != 0)
        return -ENOENT;
    if (sscanf(buf, "%x:%x:%x:%x:%x:%x",
               &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) != 6) {
        return -EINVAL;
    }
    for (i = 0; i < 6; i++) {
        if (m[i] > 0xFFu)
            return -EINVAL;
        out_mac[i] = (uint8_t)m[i];
    }
    return 0;
}

int pon_ctrl_parent_netdev(const char *ctrl_ifname, char *parent_out, size_t cap)
{
    char path[320];
    char iflink[32];
    DIR *dir;
    struct dirent *de;

    if (!ctrl_ifname || !parent_out || cap == 0)
        return -EINVAL;
    if (snprintf(path, sizeof(path), "/sys/class/net/%s/iflink", ctrl_ifname) >= (int)sizeof(path))
        return -ENAMETOOLONG;
    if (read_sysfs_trimmed(path, iflink, sizeof(iflink)) != 0)
        return -ENOENT;

    dir = opendir("/sys/class/net");
    if (!dir)
        return -errno;
    while ((de = readdir(dir)) != NULL) {
        char idx[32];
        if (de->d_name[0] == '.' || strlen(de->d_name) >= cap)
            continue;
        if (snprintf(path, sizeof(path), "/sys/class/net/%s/ifindex", de->d_name) >= (int)sizeof(path))
            continue;
        if (read_sysfs_trimmed(path, idx, sizeof(idx)) == 0 &&
            strcmp(idx, iflink) == 0) {
            memcpy(parent_out, de->d_name, strlen(de->d_name) + 1);
            closedir(dir);
            return 0;
        }
    }
    closedir(dir);
    return -ENOENT;
}

int pon_ctrl_parent_mac(const char *ctrl_ifname, uint8_t out_mac[6])
{
    char parent[32];
    int rc;

    rc = pon_ctrl_parent_netdev(ctrl_ifname, parent, sizeof(parent));
    if (rc != 0)
        return rc;
    return pon_netdev_read_mac(parent, out_mac);
}

static int cmp_name32(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}

int pon_discover_pon_devices(char names[][32], size_t max_names)
{
    DIR *dir;
    struct dirent *de;
    size_t count = 0;

    if (!names || max_names == 0)
        return -EINVAL;
    dir = opendir("/sys/class/net");
    if (!dir)
        return -errno;
    while ((de = readdir(dir)) != NULL && count < max_names) {
        char path[320];
        struct stat st;
        size_t nlen = strlen(de->d_name);
        if (de->d_name[0] == '.' || nlen >= 32)
            continue;
        if (snprintf(path, sizeof(path), "/sys/class/net/%s/xpon/serial_number", de->d_name) >= (int)sizeof(path))
            continue;
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
            memcpy(names[count], de->d_name, nlen + 1);
            count++;
        }
    }
    closedir(dir);
    if (count > 1)
        qsort(names, count, 32, cmp_name32);
    return (int)count;
}

int pon_associated_controls(const char *pon_dev, char names[][32], size_t max_names)
{
    char path[320];
    char pon_ifindex[32];
    DIR *dir;
    struct dirent *de;
    size_t count = 0;

    if (!pon_dev || !names || max_names == 0)
        return -EINVAL;
    if (snprintf(path, sizeof(path), "/sys/class/net/%s/ifindex", pon_dev) >= (int)sizeof(path))
        return -ENAMETOOLONG;
    if (read_sysfs_trimmed(path, pon_ifindex, sizeof(pon_ifindex)) != 0)
        return -ENOENT;

    dir = opendir("/sys/class/net");
    if (!dir)
        return -errno;
    while ((de = readdir(dir)) != NULL && count < max_names) {
        char type_buf[32];
        char iflink_buf[32];
        size_t nlen = strlen(de->d_name);
        if (de->d_name[0] == '.' || nlen >= 32 || strcmp(de->d_name, pon_dev) == 0)
            continue;
        if (snprintf(path, sizeof(path), "/sys/class/net/%s/type", de->d_name) >= (int)sizeof(path))
            continue;
        if (read_sysfs_trimmed(path, type_buf, sizeof(type_buf)) != 0 ||
            strcmp(type_buf, "65534") != 0) {
            continue;
        }
        if (snprintf(path, sizeof(path), "/sys/class/net/%s/iflink", de->d_name) >= (int)sizeof(path))
            continue;
        if (read_sysfs_trimmed(path, iflink_buf, sizeof(iflink_buf)) != 0 ||
            strcmp(iflink_buf, pon_ifindex) != 0) {
            continue;
        }
        memcpy(names[count], de->d_name, nlen + 1);
        count++;
    }
    closedir(dir);
    if (count > 1)
        qsort(names, count, 32, cmp_name32);
    return (int)count;
}

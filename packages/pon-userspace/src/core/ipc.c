/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L

#include "pon/ipc.h"

#include <errno.h>
#include <poll.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

void pon_event_log_init(pon_event_log_t *log)
{
    if (!log)
        return;
    memset(log, 0, sizeof(*log));
    log->next_seq = 1;
}

uint64_t pon_now_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

void pon_event_log_push(pon_event_log_t *log, const char *kind, const char *fmt, ...)
{
    size_t idx;
    va_list ap;

    if (!log || !fmt)
        return;
    if (log->next_seq == 0)
        log->next_seq = 1;

    idx = (log->head + log->count) % PON_EVENT_CAPACITY;
    if (log->count == PON_EVENT_CAPACITY) {
        idx = log->head;
        log->head = (log->head + 1) % PON_EVENT_CAPACITY;
    } else {
        log->count++;
    }

    log->items[idx].seq = log->next_seq++;
    log->items[idx].ts_ms = pon_now_ms();
    snprintf(log->items[idx].kind, sizeof(log->items[idx].kind), "%s", kind ? kind : "info");

    va_start(ap, fmt);
    vsnprintf(log->items[idx].msg, sizeof(log->items[idx].msg), fmt, ap);
    va_end(ap);
}

size_t pon_event_log_format(const pon_event_log_t *log, uint64_t after_seq, char *out, size_t cap)
{
    size_t pos = 0;
    size_t i;

    if (!out || cap == 0)
        return 0;
    out[0] = '\0';
    if (!log)
        return 0;

    for (i = 0; i < log->count; i++) {
        size_t idx = (log->head + i) % PON_EVENT_CAPACITY;
        int n;

        if (log->items[idx].seq <= after_seq)
            continue;
        if (pos + 1 >= cap)
            break;
        n = snprintf(out + pos, cap - pos, "%llu %llu %s %s\n",
                     (unsigned long long)log->items[idx].seq,
                     (unsigned long long)log->items[idx].ts_ms,
                     log->items[idx].kind,
                     log->items[idx].msg);
        if (n <= 0)
            break;
        if ((size_t)n >= cap - pos) {
            pos = cap - 1;
            break;
        }
        pos += (size_t)n;
    }
    return pos;
}

static int fill_sun(const char *socket_path, struct sockaddr_un *addr)
{
    size_t len;

    if (!socket_path || !*socket_path)
        return -EINVAL;
    len = strlen(socket_path);
    if (len >= sizeof(addr->sun_path))
        return -ENAMETOOLONG;
    memset(addr, 0, sizeof(*addr));
    addr->sun_family = AF_UNIX;
    memcpy(addr->sun_path, socket_path, len + 1);
    return 0;
}

int pon_ipc_listen(const char *socket_path)
{
    struct sockaddr_un addr;
    int fd;
    int rc;

    rc = fill_sun(socket_path, &addr);
    if (rc != 0)
        return rc;

    (void)unlink(socket_path);
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -errno;

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        int e = errno;
        close(fd);
        return -e;
    }
    if (chmod(socket_path, 0600) < 0) {
        int e = errno;
        close(fd);
        unlink(socket_path);
        return -e;
    }
    if (listen(fd, 8) < 0) {
        int e = errno;
        close(fd);
        unlink(socket_path);
        return -e;
    }
    return fd;
}

static ssize_t write_all_timeout(int fd, const char *buf, size_t len, int timeout_ms)
{
    size_t done = 0;

    while (done < len) {
        ssize_t n = write(fd, buf + done, len - done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd pfd = {.fd = fd, .events = POLLOUT, .revents = 0};
                int pr = poll(&pfd, 1, timeout_ms);
                if (pr <= 0)
                    return -ETIMEDOUT;
                continue;
            }
            return -errno;
        }
        done += (size_t)n;
    }
    return (ssize_t)done;
}

int pon_ipc_serve_client(int client_fd, pon_ipc_handler_fn handler, void *user_data)
{
    char req[512];
    char resp[16384];
    size_t rpos = 0;
    size_t resp_len;
    int rc;

    if (client_fd < 0 || !handler)
        return -EINVAL;

    while (rpos + 1 < sizeof(req)) {
        struct pollfd pfd = {.fd = client_fd, .events = POLLIN, .revents = 0};
        int pr = poll(&pfd, 1, 200);
        ssize_t n;

        if (pr < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        if (pr == 0)
            break;
        n = read(client_fd, req + rpos, sizeof(req) - 1 - rpos);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            return -errno;
        }
        if (n == 0)
            break;
        rpos += (size_t)n;
        req[rpos] = '\0';
        if (strchr(req, '\n') != NULL)
            break;
    }
    req[rpos] = '\0';
    {
        char *nl = strpbrk(req, "\r\n");
        if (nl)
            *nl = '\0';
    }

    resp[0] = '\0';
    rc = handler(user_data, req, resp, sizeof(resp));
    if (rc < 0 && resp[0] == '\0')
        snprintf(resp, sizeof(resp), "ERR %d\n", -rc);
    resp_len = strlen(resp);
    if (resp_len > 0) {
        if (write_all_timeout(client_fd, resp, resp_len, 500) < 0)
            return -EIO;
    }
    return rc;
}

int pon_ipc_query(const char *socket_path, const char *request_line, char *out, size_t out_cap)
{
    struct sockaddr_un addr;
    int fd;
    size_t rlen, total = 0;
    int rc;

    if (!request_line || !out || out_cap == 0)
        return -EINVAL;
    out[0] = '\0';

    rc = fill_sun(socket_path, &addr);
    if (rc != 0)
        return rc;

    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -errno;

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        int e = errno;
        close(fd);
        return -e;
    }

    rlen = strlen(request_line);
    if (write_all_timeout(fd, request_line, rlen, 1000) < 0) {
        close(fd);
        return -EIO;
    }
    if (rlen == 0 || request_line[rlen - 1] != '\n') {
        if (write_all_timeout(fd, "\n", 1, 1000) < 0) {
            close(fd);
            return -EIO;
        }
    }
    (void)shutdown(fd, SHUT_WR);

    while (total + 1 < out_cap) {
        struct pollfd pfd = {.fd = fd, .events = POLLIN, .revents = 0};
        int pr = poll(&pfd, 1, 2000);
        ssize_t n;

        if (pr < 0) {
            if (errno == EINTR)
                continue;
            int e = errno;
            close(fd);
            return -e;
        }
        if (pr == 0)
            break;
        n = read(fd, out + total, out_cap - 1 - total);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            int e = errno;
            close(fd);
            return -e;
        }
        if (n == 0)
            break;
        total += (size_t)n;
    }
    out[total] = '\0';
    close(fd);
    return (int)total;
}

/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PON_IPC_H
#define PON_IPC_H

#include <stddef.h>
#include <stdint.h>

#define PON_EVENT_CAPACITY 256

typedef struct {
    uint64_t next_seq;
    size_t count;
    size_t head;
    struct {
        uint64_t seq;
        uint64_t ts_ms;
        char kind[24];
        char msg[224];
    } items[PON_EVENT_CAPACITY];
} pon_event_log_t;

void pon_event_log_init(pon_event_log_t *log);
uint64_t pon_now_ms(void);
void pon_event_log_push(pon_event_log_t *log, const char *kind, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
size_t pon_event_log_format(const pon_event_log_t *log, uint64_t after_seq, char *out, size_t cap);

typedef int (*pon_ipc_handler_fn)(void *user_data, const char *cmd_line, char *resp_buf, size_t resp_cap);

int pon_ipc_listen(const char *socket_path);
int pon_ipc_serve_client(int client_fd, pon_ipc_handler_fn handler, void *user_data);
int pon_ipc_query(const char *socket_path, const char *request_line, char *out, size_t out_cap);

#endif

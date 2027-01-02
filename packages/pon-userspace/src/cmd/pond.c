/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "pon/config.h"
#include "pon/hal.h"
#include "pon/ipc.h"
#include "pon/pkt_sock.h"
#include "pon/proto.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define POND_VERSION "0.4.0"
#define POND_EX_CONFIG 78
#define OMCI_AVC_PDU_LEN 44

static volatile sig_atomic_t g_stop = 0;

static void handle_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void format_socket_path(const char *line_name, char *out, size_t cap)
{
    const char *run_dir = getenv("PON_RUN_DIR");

    if (run_dir && *run_dir)
        snprintf(out, cap, "%s/pond.%s.sock", run_dir, line_name);
    else
        snprintf(out, cap, "/run/pond.%s.sock", line_name);
}

static void print_help(void)
{
    printf("pond %s\n\n"
           "Usage:\n"
           "  pond [--config PATH] --line NAME\n"
           "  pond --help | --version\n",
           POND_VERSION);
}

static uint32_t effective_wait_timeout(uint32_t cfg_timeout)
{
    const char *env = getenv("PON_DEV_WAIT_TIMEOUT");

    if (env && *env) {
        char *end = NULL;
        unsigned long v;
        errno = 0;
        v = strtoul(env, &end, 10);
        if (errno == 0 && end && *end == '\0' && v <= 3600UL)
            return (uint32_t)v;
    }
    return cfg_timeout;
}

static int wait_for_hal(const pon_line_config_t *line, uint32_t timeout_s,
                        const pon_hal_ops_t **hal_out, pon_hal_ctx_t **ctx_out)
{
    uint64_t deadline = pon_now_ms() + (uint64_t)timeout_s * 1000ULL;

    for (;;) {
        const pon_hal_ops_t *hal = pon_hal_select(line->driver, line->device);
        if (hal && hal->open) {
            pon_hal_ctx_t *ctx = NULL;
            if (hal->open(line->device, &ctx) == 0) {
                *hal_out = hal;
                *ctx_out = ctx;
                return 0;
            }
        }
        if (g_stop)
            return -EINTR;
        if (pon_now_ms() >= deadline)
            return -ENODEV;
        {
            struct timespec ts = {.tv_sec = 0, .tv_nsec = 250000000L};
            nanosleep(&ts, NULL);
        }
    }
}

static int wait_for_netdev(const char *ifname, uint32_t timeout_s)
{
    uint64_t deadline = pon_now_ms() + (uint64_t)timeout_s * 1000ULL;

    for (;;) {
        if (pon_netdev_exists(ifname))
            return 0;
        if (g_stop)
            return -EINTR;
        if (pon_now_ms() >= deadline)
            return -ENODEV;
        {
            struct timespec ts = {.tv_sec = 0, .tv_nsec = 250000000L};
            nanosleep(&ts, NULL);
        }
    }
}

static bool serial_mismatch(const char *pending_sn, const char *active_sn)
{
    if (!pending_sn || !active_sn)
        return false;
    if (strcmp(pending_sn, "default") == 0)
        return false;
    return strcmp(pending_sn, active_sn) != 0;
}

static void maybe_epoch_bounce(const pon_hal_ops_t *hal, pon_hal_ctx_t *hal_ctx,
                               const char *pon_dev, bool mode_pending)
{
    bool is_up = false;
    char sn[64] = "";
    char act_sn[64] = "";
    bool sn_diff = false;

    if (strcmp(hal->name, "mock") == 0)
        return;
    if (pon_netdev_is_up(pon_dev, &is_up) != 0 || !is_up)
        return;

    if (hal->get_identity_text &&
        hal->get_identity_text(hal_ctx, sn, sizeof(sn), act_sn, sizeof(act_sn), NULL, 0) == 0) {
        sn_diff = serial_mismatch(sn, act_sn);
    }
    if (!mode_pending && !sn_diff)
        return;

    fprintf(stdout, "pond: bouncing %s to latch new epoch (mode_pending=%d sn_mismatch=%d)\n",
            pon_dev, mode_pending ? 1 : 0, sn_diff ? 1 : 0);
    fflush(stdout);
    if (pon_netdev_set_up(pon_dev, false) == 0) {
        struct timespec ts = {.tv_sec = 0, .tv_nsec = 50000000L};
        nanosleep(&ts, NULL);
        if (pon_netdev_set_up(pon_dev, true) != 0)
            fprintf(stderr, "pond: warning: failed to bring %s back up\n", pon_dev);
    } else {
        fprintf(stderr, "pond: warning: failed to bring %s down for epoch bounce\n", pon_dev);
    }
}

int main(int argc, char **argv)
{
    const char *config_path = "/etc/pon/pon.conf";
    const char *line_name = NULL;
    pon_full_config_t cfg;
    char err[256];
    uint32_t wait_s;
    const pon_hal_ops_t *hal = NULL;
    pon_hal_ctx_t *hal_ctx = NULL;
    bool is_mock = false;
    char norm_sn[32];
    char norm_reg[96];
    pon_line_mode_t cfg_mode = PON_MODE_UNKNOWN;
    pon_line_mode_t act_mode = PON_MODE_UNKNOWN;
    pon_line_mode_t eff_mode = PON_MODE_UNKNOWN;
    bool mode_pending = false;
    bool is_epon = false;
    const char *ctrl_dev = NULL;
    pon_hw_identity_t hw;
    uint8_t source_mac[6];
    pon_pkt_sock_t pkt;
    pon_omci_agent_t *omci = NULL;
    pon_oam_agent_t *oam = NULL;
    char sock_path[128];
    int ipc_fd = -1;
    sigset_t block_set, empty_set;
    struct sigaction sa;
    int exit_code = 0;
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_help();
            return 0;
        }
        if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-V") == 0) {
            printf("pond %s\n", POND_VERSION);
            return 0;
        }
        if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            config_path = argv[++i];
        } else if (strcmp(argv[i], "--line") == 0 && i + 1 < argc) {
            line_name = argv[++i];
        } else {
            fprintf(stderr, "pond: invalid argument '%s' (run 'pond --help')\n", argv[i]);
            return 2;
        }
    }

    if (!line_name || !*line_name) {
        fprintf(stderr, "pond: --line NAME is required\n");
        return 2;
    }

    if (pon_config_load_file(config_path, line_name, &cfg, err, sizeof(err)) != 0) {
        fprintf(stderr, "pond: config error (%s): %s\n", config_path, err);
        return POND_EX_CONFIG;
    }
    if (!cfg.line.device[0]) {
        fprintf(stderr, "pond: [line.%s] missing device\n", line_name);
        return POND_EX_CONFIG;
    }

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    memset(&pkt, 0, sizeof(pkt));
    pkt.fd = -1;

    wait_s = effective_wait_timeout(cfg.line.dev_wait_timeout);
    if (wait_for_hal(&cfg.line, wait_s, &hal, &hal_ctx) != 0) {
        if (g_stop)
            return 0;
        fprintf(stderr, "pond: no PON HAL/device '%s' appeared within %us\n",
                cfg.line.device, (unsigned int)wait_s);
        return POND_EX_CONFIG;
    }
    is_mock = (strcmp(hal->name, "mock") == 0);

    if (cfg.line.mode_set) {
        int rc = hal->set_mode(hal_ctx, cfg.line.mode);
        if (rc != 0) {
            fprintf(stderr, "pond: set_mode(%s) failed: %s\n",
                    pon_line_mode_name(cfg.line.mode), strerror(-rc));
            exit_code = 1;
            goto cleanup;
        }
    }

    if (pon_normalize_serial(cfg.line.serial_number, norm_sn, sizeof(norm_sn)) != 0) {
        fprintf(stderr, "pond: invalid serial_number '%s'\n", cfg.line.serial_number);
        exit_code = POND_EX_CONFIG;
        goto cleanup;
    }
    if (pon_normalize_registration_id(cfg.line.registration_id, norm_reg, sizeof(norm_reg)) != 0) {
        fprintf(stderr, "pond: invalid registration_id\n");
        exit_code = POND_EX_CONFIG;
        goto cleanup;
    }
    {
        int rc = hal->set_identity(hal_ctx, norm_sn, norm_reg);
        if (rc != 0) {
            fprintf(stderr, "pond: set_identity failed: %s\n", strerror(-rc));
            exit_code = 1;
            goto cleanup;
        }
    }

    if (hal->get_mode(hal_ctx, &cfg_mode, &act_mode, &mode_pending) != 0) {
        cfg_mode = cfg.line.mode_set ? cfg.line.mode : PON_MODE_UNKNOWN;
        act_mode = PON_MODE_UNKNOWN;
        mode_pending = false;
    }
    maybe_epoch_bounce(hal, hal_ctx, cfg.line.device, mode_pending);
    if (hal->get_mode(hal_ctx, &cfg_mode, &act_mode, &mode_pending) != 0) {
        cfg_mode = cfg.line.mode_set ? cfg.line.mode : PON_MODE_UNKNOWN;
        act_mode = PON_MODE_UNKNOWN;
    }
    eff_mode = cfg.line.mode_set ? cfg.line.mode :
               (act_mode != PON_MODE_UNKNOWN ? act_mode : cfg_mode);
    is_epon = pon_line_mode_is_epon(eff_mode);
    ctrl_dev = is_epon ? cfg.oam.device : cfg.omci.device;
    if (!ctrl_dev || !*ctrl_dev) {
        fprintf(stderr, "pond: missing %s device in config for line '%s'\n",
                is_epon ? "oam" : "omci", line_name);
        exit_code = POND_EX_CONFIG;
        goto cleanup;
    }

    if (!is_mock) {
        if (wait_for_netdev(ctrl_dev, wait_s) != 0) {
            if (g_stop)
                goto cleanup;
            fprintf(stderr, "pond: control device '%s' did not appear within %us\n",
                    ctrl_dev, (unsigned int)wait_s);
            exit_code = POND_EX_CONFIG;
            goto cleanup;
        }
        if (pon_netdev_set_up(ctrl_dev, true) != 0)
            fprintf(stderr, "pond: warning: failed to bring %s up\n", ctrl_dev);
    }

    memset(&hw, 0, sizeof(hw));
    (void)hal->read_hw_identity(hal_ctx, &hw);
    pon_config_resolve_defaults(&cfg, &hw);

    memcpy(source_mac, hw.mac_addr, 6);
    if (is_epon && !is_mock)
        (void)pon_ctrl_parent_mac(ctrl_dev, source_mac);

    if (!is_mock) {
        int rc = pon_pkt_sock_open(&pkt, ctrl_dev);
        if (rc != 0) {
            fprintf(stderr, "pond: open AF_PACKET on %s failed: %s\n", ctrl_dev, strerror(-rc));
            exit_code = 1;
            goto cleanup;
        }
    }

    if (is_epon) {
        oam = pon_oam_agent_create(ctrl_dev, source_mac, &cfg.oam, hal, hal_ctx);
        if (!oam) {
            fprintf(stderr, "pond: failed to initialize OAM agent\n");
            exit_code = 1;
            goto cleanup;
        }
    } else {
        omci = pon_omci_agent_create(ctrl_dev, &cfg.omci, hal, hal_ctx);
        if (!omci) {
            fprintf(stderr, "pond: failed to initialize OMCI agent\n");
            exit_code = 1;
            goto cleanup;
        }
    }

    format_socket_path(line_name, sock_path, sizeof(sock_path));
    ipc_fd = pon_ipc_listen(sock_path);
    if (ipc_fd < 0) {
        fprintf(stderr, "pond: listen %s failed: %s\n", sock_path, strerror(-ipc_fd));
        exit_code = 1;
        goto cleanup;
    }

    fprintf(stdout, "PON agent selected %s: line=%s device=%s interface=%s mode=%s hal=%s\n",
            is_epon ? "OAM" : "OMCI",
            line_name,
            cfg.line.device,
            ctrl_dev,
            pon_line_mode_name(eff_mode),
            hal->name);
    fflush(stdout);

    sigemptyset(&block_set);
    sigaddset(&block_set, SIGINT);
    sigaddset(&block_set, SIGTERM);
    sigemptyset(&empty_set);
    sigprocmask(SIG_BLOCK, &block_set, NULL);

    while (!g_stop) {
        fd_set rfds;
        fd_set efds;
        int maxfd = -1;
        struct timespec ts;
        struct timespec *ts_ptr = NULL;
        int pr;

        if (ipc_fd >= FD_SETSIZE || pkt.fd >= FD_SETSIZE) {
            fprintf(stderr, "pond: fd exceeds FD_SETSIZE (%d)\n", FD_SETSIZE);
            exit_code = 1;
            break;
        }

        if (omci) {
            int ms = pon_omci_agent_next_timeout_ms(omci);
            if (ms >= 0) {
                ts.tv_sec = ms / 1000;
                ts.tv_nsec = (long)(ms % 1000) * 1000000L;
                ts_ptr = &ts;
            }
        }

        FD_ZERO(&rfds);
        FD_ZERO(&efds);
        if (pkt.fd >= 0) {
            FD_SET(pkt.fd, &rfds);
            FD_SET(pkt.fd, &efds);
            if (pkt.fd > maxfd)
                maxfd = pkt.fd;
        }
        FD_SET(ipc_fd, &rfds);
        if (ipc_fd > maxfd)
            maxfd = ipc_fd;

        pr = pselect(maxfd + 1, &rfds, NULL, &efds, ts_ptr, &empty_set);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "pond: pselect failed: %s\n", strerror(errno));
            exit_code = 1;
            break;
        }

        if (omci)
            pon_omci_agent_tick(omci);

        if (pkt.fd >= 0 && (FD_ISSET(pkt.fd, &rfds) || FD_ISSET(pkt.fd, &efds))) {
            uint8_t rx[2048];
            uint8_t tx[2048];
            uint8_t avc[4096];

            for (;;) {
                int rlen = pon_pkt_sock_recv(&pkt, rx, sizeof(rx), NULL);
                if (rlen == -EAGAIN || rlen == -EWOULDBLOCK)
                    break;
                if (rlen < 0) {
                    if (pon_err_is_line_down(rlen)) {
                        if (omci)
                            pon_omci_agent_on_line_down(omci);
                        else if (oam)
                            pon_oam_agent_on_line_down(oam);
                        if (!pon_pkt_sock_if_present(&pkt)) {
                            fprintf(stderr, "pond: control interface %s disappeared; exiting\n", ctrl_dev);
                            g_stop = 1;
                        }
                        break;
                    }
                    if (rlen == -EINTR)
                        continue;
                    fprintf(stderr, "pond: recv error on %s: %s\n", ctrl_dev, strerror(-rlen));
                    break;
                }
                if (rlen == 0)
                    continue;

                if (omci) {
                    size_t tx_len = 0, avc_len = 0;
                    int hrc = pon_omci_agent_handle_frame(omci, rx, (size_t)rlen,
                                                          tx, sizeof(tx), &tx_len,
                                                          avc, sizeof(avc), &avc_len);
                    if (hrc == 0) {
                        if (tx_len > 0)
                            (void)pon_pkt_sock_send(&pkt, tx, tx_len);
                        for (size_t off = 0; off + OMCI_AVC_PDU_LEN <= avc_len; off += OMCI_AVC_PDU_LEN)
                            (void)pon_pkt_sock_send(&pkt, avc + off, OMCI_AVC_PDU_LEN);
                    }
                } else if (oam) {
                    size_t tx_len = 0;
                    int hrc = pon_oam_agent_handle_frame(oam, rx, (size_t)rlen,
                                                         tx, sizeof(tx), &tx_len);
                    if (hrc == 0 && tx_len > 0)
                        (void)pon_pkt_sock_send(&pkt, tx, tx_len);
                }
            }
        }

        if (FD_ISSET(ipc_fd, &rfds)) {
            for (;;) {
                int cfd = accept(ipc_fd, NULL, NULL);
                if (cfd < 0) {
                    if (errno == EAGAIN || errno == EWOULDBLOCK)
                        break;
                    if (errno == EINTR)
                        continue;
                    break;
                }
                (void)fcntl(cfd, F_SETFD, FD_CLOEXEC);
                int fl = fcntl(cfd, F_GETFL, 0);
                if (fl >= 0)
                    (void)fcntl(cfd, F_SETFL, fl | O_NONBLOCK);
                if (omci)
                    (void)pon_ipc_serve_client(cfd, pon_omci_agent_ipc_handle, omci);
                else if (oam)
                    (void)pon_ipc_serve_client(cfd, pon_oam_agent_ipc_handle, oam);
                close(cfd);
            }
        }
    }

    sigprocmask(SIG_UNBLOCK, &block_set, NULL);
    unlink(sock_path);

cleanup:
    if (ipc_fd >= 0)
        close(ipc_fd);
    pon_pkt_sock_close(&pkt);
    if (omci)
        pon_omci_agent_destroy(omci);
    if (oam)
        pon_oam_agent_destroy(oam);
    if (hal && hal_ctx && hal->close)
        hal->close(hal_ctx);
    return exit_code;
}

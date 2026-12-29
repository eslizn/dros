/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L

#include "pon/hal.h"
#include "pon/ipc.h"
#include "pon/pkt_sock.h"

#include <errno.h>
#include <libgen.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PONCTL_VERSION "0.4.0"

static void format_socket_path(const char *line_name, char *out, size_t cap)
{
    const char *run_dir = getenv("PON_RUN_DIR");

    if (run_dir && *run_dir)
        snprintf(out, cap, "%s/pond.%s.sock", run_dir, line_name);
    else
        snprintf(out, cap, "/run/pond.%s.sock", line_name);
}

static int query_daemon(const char *line_name, const char *req, char *out, size_t cap)
{
    char sock_path[128];

    format_socket_path(line_name, sock_path, sizeof(sock_path));
    return pon_ipc_query(sock_path, req, out, cap);
}

static int select_device_name(const char *requested, char *out, size_t cap)
{
    char names[16][32];
    const char *mock_dir;
    int n;

    if (requested && *requested) {
        snprintf(out, cap, "%s", requested);
        return 0;
    }
    mock_dir = getenv("PON_MOCK_DIR");
    if (mock_dir && *mock_dir) {
        snprintf(out, cap, "pon0");
        return 0;
    }
    n = pon_discover_pon_devices(names, 16);
    if (n <= 0) {
        fprintf(stderr, "ponctl: no PON device with an xpon binding was found\n");
        return -ENODEV;
    }
    if (n > 1) {
        int i;
        fprintf(stderr, "ponctl: multiple PON devices present (");
        for (i = 0; i < n; i++)
            fprintf(stderr, "%s%s", i ? ", " : "", names[i]);
        fprintf(stderr, "); select one with --device ponX\n");
        return -EINVAL;
    }
    snprintf(out, cap, "%s", names[0]);
    return 0;
}

static int open_hal_for_dev(const char *dev, const pon_hal_ops_t **hal_out, pon_hal_ctx_t **ctx_out)
{
    const pon_hal_ops_t *hal = pon_hal_select("auto", dev);
    int rc;

    if (!hal || !hal->open) {
        fprintf(stderr, "ponctl: PON device '%s' was not found or has no xpon binding\n", dev);
        return -ENODEV;
    }
    rc = hal->open(dev, ctx_out);
    if (rc != 0) {
        fprintf(stderr, "ponctl: failed to open '%s': %s\n", dev, strerror(-rc));
        return rc;
    }
    *hal_out = hal;
    return 0;
}

static void print_help_pondctl(void)
{
    printf("pondctl %s\n\n"
           "Usage:\n"
           "  pondctl status --line NAME\n"
           "  pondctl datapath --line NAME\n"
           "  pondctl events --line NAME [--after SEQUENCE]\n",
           PONCTL_VERSION);
}

static void print_help_ponctl(void)
{
    printf("ponctl %s\n\n"
           "Usage:\n"
           "  ponctl list\n"
           "  ponctl [--device ponX] status [--json]\n"
           "  ponctl [--device ponX] mode [get|show|set MODE]\n"
           "  ponctl [--device ponX] identity [show|set [--serial SN] [--registration-id ID]]\n"
           "  ponctl [--device ponX] data-path [show]\n"
           "  ponctl [--device ponX] control\n"
           "  ponctl protocol <status|datapath|events> --line NAME [--after SEQUENCE]\n"
           "  ponctl [--device ponX] show [--line NAME] [--json]\n",
           PONCTL_VERSION);
}

static int run_protocol_cmd(int argc, char **argv)
{
    const char *action = NULL;
    const char *line = NULL;
    uint64_t after = 0;
    char req[64];
    char resp[16384];
    int i, rc;

    if (argc < 1) {
        fprintf(stderr, "ponctl: missing protocol command\n");
        return 1;
    }
    action = argv[0];
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--line") == 0 && i + 1 < argc) {
            line = argv[++i];
        } else if (strcmp(argv[i], "--after") == 0 && i + 1 < argc) {
            char *end = NULL;
            errno = 0;
            after = strtoull(argv[++i], &end, 10);
            if (errno != 0 || !end || *end != '\0') {
                fprintf(stderr, "ponctl: invalid event sequence\n");
                return 1;
            }
        } else {
            fprintf(stderr, "ponctl: unknown argument '%s'\n", argv[i]);
            return 1;
        }
    }
    if (!line || !*line) {
        fprintf(stderr, "ponctl: --line NAME is required\n");
        return 1;
    }

    if (strcmp(action, "status") == 0)
        snprintf(req, sizeof(req), "STATUS 1");
    else if (strcmp(action, "datapath") == 0)
        snprintf(req, sizeof(req), "DATAPATH 1");
    else if (strcmp(action, "events") == 0)
        snprintf(req, sizeof(req), "EVENTS 1 %llu", (unsigned long long)after);
    else {
        fprintf(stderr, "ponctl: unknown protocol action '%s'\n", action);
        return 1;
    }

    rc = query_daemon(line, req, resp, sizeof(resp));
    if (rc < 0) {
        fprintf(stderr, "ponctl: daemon query failed for line '%s': %s\n", line, strerror(-rc));
        return 1;
    }
    fputs(resp, stdout);
    return 0;
}

static int show_identity(const pon_hal_ops_t *hal, pon_hal_ctx_t *ctx)
{
    char sn[64] = "";
    char act_sn[64] = "";
    char reg[128] = "";
    int rc;

    rc = hal->get_identity_text(ctx, sn, sizeof(sn), act_sn, sizeof(act_sn), reg, sizeof(reg));
    if (rc != 0) {
        fprintf(stderr, "ponctl: identity read failed: %s\n", strerror(-rc));
        return 1;
    }
    printf("serial_number: %s\n", sn);
    printf("active_serial_number: %s\n", act_sn);
    printf("registration_id: %s\n", reg);
    return 0;
}

static int show_mode(const pon_hal_ops_t *hal, pon_hal_ctx_t *ctx, const char *dev)
{
    pon_line_mode_t cfg_m = PON_MODE_UNKNOWN, act_m = PON_MODE_UNKNOWN;
    bool pending = false;
    char ctrls[8][32];
    int n, i, rc;

    rc = hal->get_mode(ctx, &cfg_m, &act_m, &pending);
    if (rc != 0) {
        fprintf(stderr, "ponctl: mode get failed: %s\n", strerror(-rc));
        return 1;
    }
    printf("configured=%s\n", pon_line_mode_name(cfg_m));
    printf("active=%s\n", act_m == PON_MODE_UNKNOWN ? "none" : pon_line_mode_name(act_m));
    printf("pending=%d\n", pending ? 1 : 0);
    if (strcmp(hal->name, "mock") != 0) {
        n = pon_associated_controls(dev, ctrls, 8);
        printf("controls=");
        if (n <= 0) {
            printf("none\n");
        } else {
            for (i = 0; i < n; i++)
                printf("%s%s", i ? "," : "", ctrls[i]);
            printf("\n");
        }
    }
    return 0;
}

static int print_datapath_text(const pon_hal_ops_t *hal, pon_hal_ctx_t *ctx)
{
    pon_datapath_spec_t spec;
    bool configured = false;
    uint32_t pending = 0;
    size_t i;
    int rc;

    rc = hal->read_datapath(ctx, &spec, &configured, &pending);
    if (rc != 0) {
        fprintf(stderr, "ponctl: read data_path failed: %s\n", strerror(-rc));
        return 1;
    }
    printf("configured=%d count=%zu pending=%u", configured ? 1 : 0, spec.count, (unsigned int)pending);
    for (i = 0; i < spec.count; i++) {
        const pon_datapath_entry_t *e = &spec.entries[i];
        printf(" path=%u:%u:%u:%02x:%u",
               (unsigned int)e->alloc_id,
               (unsigned int)e->gem_id,
               (unsigned int)e->vlan_id,
               (unsigned int)e->pbit_mask,
               e->multicast ? 1u : 0u);
    }
    printf("\n");
    return 0;
}

int main(int argc, char **argv)
{
    char prog_copy[256];
    const char *prog;
    const char *req_dev = NULL;
    int idx = 1;
    const char *cmd;
    char dev[32];
    const pon_hal_ops_t *hal = NULL;
    pon_hal_ctx_t *ctx = NULL;
    int exit_code = 0;

    snprintf(prog_copy, sizeof(prog_copy), "%s", argc > 0 ? argv[0] : "ponctl");
    prog = basename(prog_copy);

    if (strcmp(prog, "pondctl") == 0) {
        if (argc < 2 || strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0 ||
            strcmp(argv[1], "help") == 0) {
            print_help_pondctl();
            return 0;
        }
        if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-V") == 0) {
            printf("pondctl %s\n", PONCTL_VERSION);
            return 0;
        }
        return run_protocol_cmd(argc - 1, argv + 1);
    }

    if (idx < argc && (strcmp(argv[idx], "-d") == 0 || strcmp(argv[idx], "--device") == 0)) {
        if (idx + 1 >= argc) {
            fprintf(stderr, "ponctl: --device requires a netdev name\n");
            return 1;
        }
        req_dev = argv[idx + 1];
        idx += 2;
    }

    if (idx >= argc || strcmp(argv[idx], "help") == 0 ||
        strcmp(argv[idx], "--help") == 0 || strcmp(argv[idx], "-h") == 0) {
        print_help_ponctl();
        return 0;
    }
    cmd = argv[idx];

    if (strcmp(cmd, "--version") == 0 || strcmp(cmd, "-V") == 0) {
        printf("ponctl %s\n", PONCTL_VERSION);
        return 0;
    }
    if (strcmp(cmd, "protocol") == 0)
        return run_protocol_cmd(argc - idx - 1, argv + idx + 1);

    if (strcmp(cmd, "list") == 0) {
        char names[16][32];
        int n, i;
        if (req_dev || idx + 1 != argc) {
            fprintf(stderr, "ponctl: list does not accept --device or extra arguments\n");
            return 1;
        }
        n = pon_discover_pon_devices(names, 16);
        if (n <= 0) {
            fprintf(stderr, "ponctl: no PON device with an xpon binding was found\n");
            return 1;
        }
        for (i = 0; i < n; i++) {
            char ctrls[8][32];
            int nc = pon_associated_controls(names[i], ctrls, 8);
            int j;
            printf("device=%s controls=", names[i]);
            if (nc <= 0)
                printf("none");
            else
                for (j = 0; j < nc; j++)
                    printf("%s%s", j ? "," : "", ctrls[j]);
            printf(" xpon=/sys/class/net/%s/xpon\n", names[i]);
        }
        return 0;
    }

    if (select_device_name(req_dev, dev, sizeof(dev)) != 0)
        return 1;
    if (open_hal_for_dev(dev, &hal, &ctx) != 0)
        return 1;

    if (strcmp(cmd, "status") == 0) {
        bool as_json = false;
        char buf[8192];
        int rc;

        if (idx + 2 == argc && strcmp(argv[idx + 1], "--json") == 0)
            as_json = true;
        else if (idx + 1 != argc) {
            fprintf(stderr, "ponctl: invalid status arguments\n");
            exit_code = 1;
            goto out;
        }
        rc = hal->format_status(ctx, as_json, buf, sizeof(buf));
        if (rc != 0) {
            fprintf(stderr, "ponctl: status failed: %s\n", strerror(-rc));
            exit_code = 1;
            goto out;
        }
        fputs(buf, stdout);
    } else if (strcmp(cmd, "control") == 0) {
        char ctrls[8][32];
        int nc = pon_associated_controls(dev, ctrls, 8);
        int i;
        for (i = 0; i < nc; i++)
            printf("%s\n", ctrls[i]);
    } else if (strcmp(cmd, "mode") == 0) {
        if (idx + 1 == argc ||
            (idx + 2 == argc && (strcmp(argv[idx + 1], "get") == 0 || strcmp(argv[idx + 1], "show") == 0))) {
            exit_code = show_mode(hal, ctx, dev);
        } else if (idx + 3 == argc && strcmp(argv[idx + 1], "set") == 0) {
            pon_line_mode_t m;
            int rc;
            if (pon_line_mode_parse(argv[idx + 2], &m) != 0) {
                fprintf(stderr, "ponctl: mode must be gpon, xgpon, xgspon, epon-1g, epon-10g-1g, or epon-10g-10g\n");
                exit_code = 1;
                goto out;
            }
            rc = hal->set_mode(ctx, m);
            if (rc != 0) {
                fprintf(stderr, "ponctl: mode set failed: %s\n", strerror(-rc));
                exit_code = 1;
                goto out;
            }
            exit_code = show_mode(hal, ctx, dev);
        } else {
            fprintf(stderr, "ponctl: usage: mode [get|show|set MODE]\n");
            exit_code = 1;
        }
    } else if (strcmp(cmd, "identity") == 0) {
        if (idx + 1 == argc || (idx + 2 == argc && strcmp(argv[idx + 1], "show") == 0)) {
            exit_code = show_identity(hal, ctx);
        } else if (idx + 2 <= argc && strcmp(argv[idx + 1], "set") == 0) {
            char norm_sn[32] = "";
            char norm_reg[96] = "";
            bool has_sn = false, has_reg = false;
            int i, rc;

            for (i = idx + 2; i < argc; i++) {
                if (strcmp(argv[i], "--serial") == 0 && i + 1 < argc) {
                    if (pon_normalize_serial(argv[++i], norm_sn, sizeof(norm_sn)) != 0) {
                        fprintf(stderr, "ponctl: invalid --serial value\n");
                        exit_code = 1;
                        goto out;
                    }
                    has_sn = true;
                } else if (strcmp(argv[i], "--registration-id") == 0 && i + 1 < argc) {
                    if (pon_normalize_registration_id(argv[++i], norm_reg, sizeof(norm_reg)) != 0) {
                        fprintf(stderr, "ponctl: invalid --registration-id value\n");
                        exit_code = 1;
                        goto out;
                    }
                    has_reg = true;
                } else {
                    fprintf(stderr, "ponctl: unknown or incomplete argument '%s'\n", argv[i]);
                    exit_code = 1;
                    goto out;
                }
            }
            if (!has_sn && !has_reg) {
                fprintf(stderr, "ponctl: identity set requires --serial or --registration-id\n");
                exit_code = 1;
                goto out;
            }
            rc = hal->set_identity(ctx, has_sn ? norm_sn : NULL, has_reg ? norm_reg : NULL);
            if (rc != 0) {
                fprintf(stderr, "ponctl: identity set failed: %s\n", strerror(-rc));
                exit_code = 1;
                goto out;
            }
            exit_code = show_identity(hal, ctx);
        } else {
            fprintf(stderr, "ponctl: usage: identity [show|set [--serial SN] [--registration-id ID]]\n");
            exit_code = 1;
        }
    } else if (strcmp(cmd, "data-path") == 0 || strcmp(cmd, "datapath") == 0) {
        if (idx + 1 == argc || (idx + 2 == argc && strcmp(argv[idx + 1], "show") == 0)) {
            exit_code = print_datapath_text(hal, ctx);
        } else {
            fprintf(stderr, "ponctl: usage: data-path [show]\n");
            exit_code = 1;
        }
    } else if (strcmp(cmd, "show") == 0) {
        const char *line = "line0";
        bool as_json = false;
        char hw_buf[8192];
        char sn[64] = "", act_sn[64] = "", reg[128] = "";
        char proto_buf[16384];
        int i, prc;

        for (i = idx + 1; i < argc; i++) {
            if (strcmp(argv[i], "--line") == 0 && i + 1 < argc)
                line = argv[++i];
            else if (strcmp(argv[i], "--json") == 0)
                as_json = true;
            else {
                fprintf(stderr, "ponctl: unknown argument '%s'\n", argv[i]);
                exit_code = 1;
                goto out;
            }
        }
        hw_buf[0] = '\0';
        (void)hal->format_status(ctx, as_json, hw_buf, sizeof(hw_buf));
        (void)hal->get_identity_text(ctx, sn, sizeof(sn), act_sn, sizeof(act_sn), reg, sizeof(reg));
        prc = query_daemon(line, "STATUS 1", proto_buf, sizeof(proto_buf));

        if (as_json) {
            size_t hlen = strlen(hw_buf);
            while (hlen > 0 && hw_buf[hlen - 1] == '\n')
                hw_buf[--hlen] = '\0';
            printf("{\"device\":\"%s\",\"line\":\"%s\",\"serial_number\":\"%s\","
                   "\"active_serial_number\":\"%s\",\"registration_id\":\"%s\","
                   "\"protocol_running\":%s,\"hardware\":%s}\n",
                   dev, line, sn, act_sn, reg,
                   prc >= 0 ? "true" : "false",
                   hw_buf[0] ? hw_buf : "{}");
        } else {
            if (hw_buf[0])
                fputs(hw_buf, stdout);
            printf("\n[identity]\nserial_number: %s\nactive_serial_number: %s\nregistration_id: %s\n",
                   sn, act_sn, reg);
            printf("\n[protocol]\n");
            if (prc >= 0)
                fputs(proto_buf, stdout);
            else
                printf("state: daemon not running (%s)\n", strerror(-prc));
        }
    } else {
        fprintf(stderr, "ponctl: unknown command '%s'; run 'ponctl --help'\n", cmd);
        exit_code = 1;
    }

out:
    hal->close(ctx);
    return exit_code;
}

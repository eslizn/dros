/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L

#include "pon/buf.h"
#include "pon/config.h"
#include "pon/crypto_cmac.h"
#include "pon/datapath.h"
#include "pon/hal.h"
#include "pon/hal_internal.h"
#include "pon/ipc.h"
#include "pon/pkt_sock.h"

#include <assert.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static void assert_hex_eq(const uint8_t *actual, size_t len, const char *expected_hex)
{
    uint8_t exp[128];
    int n = pon_hex_decode(expected_hex, exp, sizeof(exp));
    assert(n == (int)len);
    assert(memcmp(actual, exp, len) == 0);
}

static void test_buf(void)
{
    uint8_t raw[16];
    pon_writer_t w;
    pon_reader_t r;
    uint8_t b = 0;
    uint16_t h = 0;
    uint32_t d = 0;
    const uint8_t *sl;
    uint8_t dec[8];
    char hex[17];
    uint8_t fw[8];

    pon_writer_init(&w, raw, 10);
    assert(pon_write_u8(&w, 0x12));
    assert(pon_write_be16(&w, 0x3456));
    assert(pon_write_be32(&w, 0x789ABCDEu));
    assert(pon_write_zeros(&w, 3));
    assert(!w.overflow);
    assert(w.len == 10);
    assert(!pon_write_u8(&w, 0xFF));
    assert(w.overflow);

    pon_reader_init(&r, raw, w.len);
    assert(pon_reader_rem(&r) == 10);
    assert(pon_read_u8(&r, &b) && b == 0x12);
    assert(pon_read_be16(&r, &h) && h == 0x3456);
    assert(pon_read_be32(&r, &d) && d == 0x789ABCDEu);
    sl = pon_read_slice(&r, 3);
    assert(sl && sl[0] == 0 && sl[1] == 0 && sl[2] == 0);
    assert(pon_reader_rem(&r) == 0);
    assert(!pon_read_u8(&r, &b));

    assert(pon_hex_decode("DeAdBeEf", dec, sizeof(dec)) == 4);
    assert(dec[0] == 0xDE && dec[1] == 0xAD && dec[2] == 0xBE && dec[3] == 0xEF);
    pon_hex_encode(dec, 4, hex);
    assert(strcmp(hex, "deadbeef") == 0);
    assert(pon_hex_decode("abc", dec, sizeof(dec)) < 0);
    assert(pon_hex_decode("zz", dec, sizeof(dec)) < 0);
    assert(pon_hex_decode("01020304", dec, 2) == -ENOSPC);

    pon_fixed_width_left((const uint8_t *)"AB", 2, fw, 5);
    assert(memcmp(fw, "AB\0\0\0", 5) == 0);
    pon_fixed_width_right((const uint8_t *)"AB", 2, fw, 5);
    assert(memcmp(fw, "\0\0\0AB", 5) == 0);
    pon_fixed_width_left((const uint8_t *)"ABCDEFGH", 8, fw, 4);
    assert(memcmp(fw, "ABCD", 4) == 0);
}

static void test_crypto_cmac(void)
{
    uint8_t key[16];
    uint8_t msg[64];
    uint8_t ct[16];
    uint8_t mac[16];
    uint8_t rnd[32];
    bool any_nonzero = false;
    size_t i;

    assert(pon_hex_decode("2b7e151628aed2a6abf7158809cf4f3c", key, 16) == 16);
    assert(pon_hex_decode(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52ef"
        "f69f2445df4f9b17ad2b417be66c3710",
        msg, 64) == 64);

    /* NIST FIPS 197 single block vector */
    pon_aes128_encrypt_block(key, msg, ct);
    assert_hex_eq(ct, 16, "3ad77bb40d7a3660a89ecaf32466ef97");

    /* NIST SP 800-38B / RFC 4493 vectors */
    pon_aes128_cmac(key, NULL, 0, mac);
    assert_hex_eq(mac, 16, "bb1d6929e95937287fa37d129b756746");

    pon_aes128_cmac(key, msg, 16, mac);
    assert_hex_eq(mac, 16, "070a16b46b4d4144f79bdd9dd04a287c");

    pon_aes128_cmac(key, msg, 40, mac);
    assert_hex_eq(mac, 16, "dfa66747de9ae63030ca32611497c827");

    pon_aes128_cmac(key, msg, 64, mac);
    assert_hex_eq(mac, 16, "51f0bebf7e3b9d92fc49741779363cfe");

    assert(pon_fill_random(rnd, 0) == 0);
    assert(pon_fill_random(rnd, sizeof(rnd)) == 0);
    for (i = 0; i < sizeof(rnd); i++) {
        if (rnd[i] != 0)
            any_nonzero = true;
    }
    assert(any_nonzero);
}

static void test_config_and_defaults(void)
{
    static const char *ini =
        "# sample config\n"
        "[line.line0]\n"
        "device = pon0 # inline comment\n"
        "driver = mock ; semicolon comment\n"
        "mode = 'xgspon'\n"
        "serial_number = \"FHTT01020304\"\n"
        "registration_id = text:hello\n"
        "dev_wait_timeout = 7\n"
        "\n"
        "[omci.line0]\n"
        "device = omci0\n"
        "omcc_version = 0x86\n"
        "alcl_hgu = yes\n"
        "disable_enhanced_security = true\n"
        "alloc_id_timeout = 0\n"
        "loid = \"user#1\"\n"
        "\n"
        "[oam.line0]\n"
        "device = oam0\n"
        "operator = ctc\n"
        "ctc_oui = 0x112233\n"
        "ctc_versions = 21, 0x30 21\n"
        "chipset_id = 01f2cce4010c060e\n"
        "auth_info = 314c7e0d19c83f670037\n"
        "ge_ports = 4\n"
        "force_service_ready = on\n"
        "huawei_compat = 1\n";

    pon_full_config_t cfg;
    pon_hw_identity_t hw;
    char err[128];
    uint8_t sn[8];
    uint8_t mac[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};

    assert(pon_config_parse_str(ini, "line0", &cfg, err, sizeof(err)) == 0);
    assert(strcmp(cfg.line.device, "pon0") == 0);
    assert(strcmp(cfg.line.driver, "mock") == 0);
    assert(cfg.line.mode_set && cfg.line.mode == PON_MODE_XGSPON);
    assert(cfg.line.dev_wait_timeout == 7);
    assert(cfg.omci.omcc_version == 0x86);
    assert(cfg.omci.alcl_hgu);
    assert(cfg.omci.disable_enhanced_security);
    assert(cfg.omci.alloc_id_timeout == 0);
    assert(cfg.omci.loid_len == 6 && memcmp(cfg.omci.loid, "user#1", 6) == 0);
    assert(cfg.oam.ctc_oui[0] == 0x11 && cfg.oam.ctc_oui[1] == 0x22 && cfg.oam.ctc_oui[2] == 0x33);
    assert(cfg.oam.ctc_versions_len == 2 && cfg.oam.ctc_versions[0] == 0x21 && cfg.oam.ctc_versions[1] == 0x30);
    assert(cfg.oam.chipset_id_set);
    assert(cfg.oam.ge_ports == 4);
    assert(cfg.oam.force_service_ready && cfg.oam.huawei_compat);

    /* Tier 2: FiberHome FHTT active serial + DT model + OS version */
    memset(&hw, 0, sizeof(hw));
    hw.has_active_serial = true;
    memcpy(hw.active_serial, "FHTT\x01\x02\x03\x04", 8);
    snprintf(hw.dt_model, sizeof(hw.dt_model), "Generic Board Rev 2");
    snprintf(hw.os_version, sizeof(hw.os_version), "dros-1.0");
    hw.chipset_id[2] = 0x75;
    hw.chipset_id[3] = 0x81;

    pon_config_resolve_defaults(&cfg, &hw);
    assert(cfg.omci.vendor_id_len == 4 && memcmp(cfg.omci.vendor_id, "FHTT", 4) == 0);
    assert(cfg.oam.vendor_id_len == 4 && memcmp(cfg.oam.vendor_id, "FHTT", 4) == 0);
    assert(memcmp(cfg.omci.equipment_id, "Generic-Board-Rev-2", 19) == 0);
    assert(memcmp(cfg.omci.sw_version, "dros-1.0", 8) == 0);
    assert(cfg.omci.operator_id_len == 3 && memcmp(cfg.omci.operator_id, "CTC", 3) == 0);
    assert(cfg.omci.serial_number_len == 8 && memcmp(cfg.omci.serial_number, "FHTT\x01\x02\x03\x04", 8) == 0);
    assert(cfg.oam.has_active_serial && memcmp(cfg.oam.active_serial, "FHTT\x01\x02\x03\x04", 8) == 0);
    /* Explicit chipset_id in config wins over hw */
    assert(cfg.oam.chipset_id[0] == 0x01 && cfg.oam.chipset_id[1] == 0xF2);

    /* Tier 3: DROS fallback when hw empty & config empty */
    assert(pon_config_parse_str("[line.l1]\ndevice = pon1\n[oam.l1]\ndevice = oam1\n",
                                "l1", &cfg, err, sizeof(err)) == 0);
    memset(&hw, 0, sizeof(hw));
    hw.chipset_id[2] = 0x75;
    hw.chipset_id[3] = 0x81;
    pon_config_resolve_defaults(&cfg, &hw);
    assert(cfg.omci.vendor_id_len == 4 && memcmp(cfg.omci.vendor_id, "DROS", 4) == 0);
    assert(cfg.omci.equipment_id_len == 8 && memcmp(cfg.omci.equipment_id, "DROS-ONU", 8) == 0);
    assert(cfg.omci.hw_version_len == 4 && memcmp(cfg.omci.hw_version, "DROS", 4) == 0);
    assert(cfg.omci.sw_version_len == 4 && memcmp(cfg.omci.sw_version, "DROS", 4) == 0);
    assert(cfg.oam.chipset_id_set && cfg.oam.chipset_id[2] == 0x75 && cfg.oam.chipset_id[3] == 0x81);

    /* Serial encoders */
    pon_oam_encode_onu_serial(&cfg.oam, mac, sn);
    assert(memcmp(sn, "DROS\x22\x33\x44\x55", 8) == 0);
    cfg.oam.has_active_serial = true;
    memcpy(cfg.oam.active_serial, "HWTC\xAA\xBB\xCC\xDD", 8);
    pon_oam_encode_onu_serial(&cfg.oam, mac, sn);
    assert(memcmp(sn, "HWTC\xAA\xBB\xCC\xDD", 8) == 0);

    memcpy(cfg.omci.serial_number, "FHTT01020304", 12);
    cfg.omci.serial_number_len = 12;
    pon_omci_encode_onu_serial(&cfg.omci, sn);
    assert(memcmp(sn, "FHTT\x01\x02\x03\x04", 8) == 0);

    memcpy(cfg.omci.serial_number, "hex:48575443aabbccdd", 20);
    cfg.omci.serial_number_len = 20;
    pon_omci_encode_onu_serial(&cfg.omci, sn);
    assert(memcmp(sn, "HWTC\xAA\xBB\xCC\xDD", 8) == 0);

    memcpy(cfg.omci.serial_number, "bad", 3);
    cfg.omci.serial_number_len = 3;
    pon_omci_encode_onu_serial(&cfg.omci, sn);
    assert(memcmp(sn, "DROS\0\0\0\0", 8) == 0);

    /* IEEE ignores invalid CTC fields */
    assert(pon_config_parse_str(
               "[line.l2]\ndevice=pon0\n[oam.l2]\noperator=ieee\nctc_oui=bad\nctc_versions=bad\n",
               "l2", &cfg, err, sizeof(err)) == 0);
    assert(strcmp(cfg.oam.operator_mode, "ieee") == 0);

    /* Invalid cases */
    assert(pon_config_parse_str("[omci.x]\ndevice=omci0\n", "x", &cfg, err, sizeof(err)) == -ENOENT);
    assert(pon_config_parse_str("[line.x]\nmode=bogus\n", "x", &cfg, err, sizeof(err)) == -EINVAL);
    assert(pon_config_parse_str("[line.x]\ndevice=\"unterminated\n", "x", &cfg, err, sizeof(err)) == -EINVAL);
}

static int echo_handler(void *ud, const char *cmd, char *resp, size_t cap)
{
    int *calls = (int *)ud;
    (*calls)++;
    snprintf(resp, cap, "OK %s\n", cmd);
    return 0;
}

static void test_ipc(void)
{
    pon_event_log_t log;
    char out[4096];
    char dir_tmpl[] = "/tmp/pon-ipc-test-XXXXXX";
    char *dir;
    char sock_path[128];
    struct stat st;
    int srv_fd;
    pid_t pid;
    int status = 0;
    int calls = 0;
    size_t i;

    pon_event_log_init(&log);
    for (i = 0; i < PON_EVENT_CAPACITY + 5; i++)
        pon_event_log_push(&log, "test", "ev-%zu", i);
    assert(log.count == PON_EVENT_CAPACITY);
    assert(pon_event_log_format(&log, PON_EVENT_CAPACITY + 3, out, sizeof(out)) > 0);
    assert(strstr(out, "ev-259") != NULL);
    assert(strstr(out, "ev-260") != NULL);
    assert(strstr(out, "ev-258") == NULL);

    dir = mkdtemp(dir_tmpl);
    assert(dir != NULL);
    snprintf(sock_path, sizeof(sock_path), "%s/pond.line0.sock", dir);

    srv_fd = pon_ipc_listen(sock_path);
    assert(srv_fd >= 0);
    assert(stat(sock_path, &st) == 0);
    assert((st.st_mode & 0777) == 0600);

    pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        char qresp[256];
        int n = pon_ipc_query(sock_path, "STATUS 1", qresp, sizeof(qresp));
        _exit((n > 0 && strcmp(qresp, "OK STATUS 1\n") == 0) ? 0 : 1);
    }
    {
        int cfd = -1;
        int tries;
        for (tries = 0; tries < 100 && cfd < 0; tries++) {
            cfd = accept(srv_fd, NULL, NULL);
            if (cfd < 0) {
                struct timespec ts = {.tv_sec = 0, .tv_nsec = 5000000L};
                nanosleep(&ts, NULL);
            }
        }
        assert(cfd >= 0);
        assert(pon_ipc_serve_client(cfd, echo_handler, &calls) == 0);
        close(cfd);
    }
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(calls == 1);

    close(srv_fd);
    unlink(sock_path);
    rmdir(dir);
}

static void write_file(const char *dir, const char *name, const char *content)
{
    char path[256];
    FILE *fp;

    snprintf(path, sizeof(path), "%s/%s", dir, name);
    fp = fopen(path, "w");
    assert(fp != NULL);
    assert(fputs(content, fp) >= 0);
    fclose(fp);
}

static void test_hal_and_mock(void)
{
    char norm[96];
    pon_status_snapshot_t snap;
    char out[4096];
    pon_datapath_spec_t dp;
    bool dp_cfg = false;
    uint32_t pending = 0;
    char dir_tmpl[] = "/tmp/pon-mock-test-XXXXXX";
    char *dir;
    const pon_hal_ops_t *hal;
    pon_hal_ctx_t *ctx = NULL;
    pon_line_mode_t cm = PON_MODE_UNKNOWN, am = PON_MODE_UNKNOWN;
    bool mode_pending = false;
    pon_hw_identity_t hw;
    uint8_t msk[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    char sn[64], act[64], reg[128];

    assert(pon_line_mode_is_epon(PON_MODE_EPON_1G));
    assert(pon_line_mode_is_epon(PON_MODE_EPON_10G_1G));
    assert(pon_line_mode_is_epon(PON_MODE_EPON_10G_10G));
    assert(!pon_line_mode_is_epon(PON_MODE_GPON));
    assert(!pon_line_mode_is_epon(PON_MODE_XGPON));
    assert(!pon_line_mode_is_epon(PON_MODE_XGSPON));

    assert(pon_normalize_serial("", norm, sizeof(norm)) == 0 && strcmp(norm, "default") == 0);
    assert(pon_normalize_serial("DEFAULT", norm, sizeof(norm)) == 0 && strcmp(norm, "default") == 0);
    assert(pon_normalize_serial("FHTT01020304", norm, sizeof(norm)) == 0 &&
           strcmp(norm, "4648545401020304") == 0);
    assert(pon_normalize_serial("46485454AABBCCDD", norm, sizeof(norm)) == 0 &&
           strcmp(norm, "46485454aabbccdd") == 0);
    assert(pon_normalize_serial("bad", norm, sizeof(norm)) == -EINVAL);

    assert(pon_normalize_registration_id("", norm, sizeof(norm)) == 0 && strcmp(norm, "default") == 0);
    assert(pon_normalize_registration_id("text:AB", norm, sizeof(norm)) == 0 &&
           strlen(norm) == 72 && strncmp(norm, "41420000", 8) == 0);
    assert(pon_normalize_registration_id("1234567890123456789012345678901234567", norm, sizeof(norm)) == -EINVAL);

    /* SFF-8472 conversion & JSON/human formatting */
    pon_status_snapshot_init(&snap);
    pon_status_add_s32(&snap.groups[1], "temperature_8472", -128);
    pon_status_add_u32(&snap.groups[1], "voltage_8472", 33000);
    pon_status_add_u32(&snap.groups[1], "tx_bias_8472", 10000);
    pon_status_add_u32(&snap.groups[1], "tx_power_8472", 0);
    pon_status_add_u32(&snap.groups[1], "rx_power_8472", 18);
    pon_status_add_u64(&snap.groups[4], "xgtc_rx", UINT64_MAX);
    pon_status_convert_optics(&snap);
    assert(pon_status_format(&snap, false, out, sizeof(out)) == 0);
    assert(strstr(out, "temperature_celsius: -0.50\n") != NULL);
    assert(strstr(out, "voltage_volts: 3.30\n") != NULL);
    assert(strstr(out, "tx_bias_ma: 20.00\n") != NULL);
    assert(strstr(out, "tx_power_dbm: -40.00\n") != NULL);
    assert(strstr(out, "rx_power_dbm: -27.45\n") != NULL);
    assert(pon_status_format(&snap, true, out, sizeof(out)) == 0);
    assert(strstr(out, "{\"schema_version\":1,") == out);
    assert(strstr(out, "\"xgtc_rx\":\"18446744073709551615\"") != NULL);

    /* Datapath text parse & replace format */
    assert(pon_datapath_parse_text("configured=1 count=2 pending=0 path=256:100:41:ff:0 path=65535:4095:65535:01:1\n",
                                   &dp, &dp_cfg, &pending) == 0);
    assert(dp_cfg && dp.count == 2 && pending == 0);
    assert(dp.entries[0].alloc_id == 256 && !dp.entries[0].multicast);
    assert(dp.entries[1].alloc_id == PON_ALLOC_ID_MULTICAST && dp.entries[1].multicast);
    assert(pon_datapath_format_replace(&dp, out, sizeof(out)) == 0);
    assert(strcmp(out, "replace 256:100:41:ff:0 65535:4095:65535:01:1\n") == 0);
    assert(pon_datapath_parse_text("configured=1 count=1 pending=1 path=300:101:10:0f\n",
                                   &dp, &dp_cfg, &pending) == 0);
    assert(dp.count == 1 && !dp.entries[0].multicast && dp.entries[0].pbit_mask == 0x0f);

    /* Mock HAL directory backend */
    dir = mkdtemp(dir_tmpl);
    assert(dir != NULL);
    write_file(dir, "active_mode", "xgpon\n");
    write_file(dir, "active_serial_number", "4648545401020304\n");
    write_file(dir, "force_eagain", "once\n");
    write_file(dir, "dt_model", "Mock Board\n");
    write_file(dir, "os_version", "dros-9\n");

    setenv("PON_MOCK_DIR", dir, 1);
    assert(pon_hal_select("bogus", "pon0") == NULL);
    hal = pon_hal_select("auto", "pon0");
    assert(hal != NULL && strcmp(hal->name, "mock") == 0);
    assert(hal->open("pon0", &ctx) == 0);

    assert(hal->set_mode(ctx, PON_MODE_XGSPON) == 0);
    assert(hal->get_mode(ctx, &cm, &am, &mode_pending) == 0);
    assert(cm == PON_MODE_XGSPON && am == PON_MODE_XGPON && mode_pending);

    assert(hal->set_identity(ctx, "46485454aabbccdd", "default") == 0);
    assert(hal->get_identity_text(ctx, sn, sizeof(sn), act, sizeof(act), reg, sizeof(reg)) == 0);
    assert(strcmp(sn, "46485454aabbccdd") == 0);
    assert(strcmp(act, "4648545401020304") == 0);
    assert(strcmp(reg, "default-zero") == 0);

    assert(hal->read_hw_identity(ctx, &hw) == 0);
    assert(hw.has_active_serial && memcmp(hw.active_serial, "FHTT\x01\x02\x03\x04", 8) == 0);
    assert(strcmp(hw.dt_model, "Mock Board") == 0);
    assert(strcmp(hw.os_version, "dros-9") == 0);

    dp.count = 1;
    dp.entries[0].alloc_id = 256;
    dp.entries[0].gem_id = 100;
    dp.entries[0].vlan_id = 41;
    dp.entries[0].pbit_mask = 0xFF;
    dp.entries[0].multicast = false;
    assert(hal->apply_datapath(ctx, &dp) == -EAGAIN);
    assert(hal->apply_datapath(ctx, &dp) == 0);
    assert(hal->read_datapath(ctx, &dp, &dp_cfg, &pending) == 0);
    assert(dp_cfg && dp.count == 1 && dp.entries[0].gem_id == 100);
    assert(hal->clear_datapath(ctx) == 0);
    assert(hal->read_datapath(ctx, &dp, &dp_cfg, &pending) == 0);
    assert(!dp_cfg && dp.count == 0);

    assert(hal->install_omci_msk(ctx, msk) == 0);
    assert(hal->set_service_ready(ctx, true) == 0);
    assert(hal->format_status(ctx, true, out, sizeof(out)) == 0);
    assert(strstr(out, "\"service_ready\":true") != NULL);

    hal->close(ctx);
    unsetenv("PON_MOCK_DIR");

    {
        static const char *const files[] = {
            "active_mode", "configured_mode", "active_serial_number", "serial_number",
            "registration_id", "force_eagain", "dt_model", "os_version",
            "data_path", "omci_msk", "service_ready"
        };
        size_t i;
        for (i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
            char p[256];
            snprintf(p, sizeof(p), "%s/%s", dir, files[i]);
            unlink(p);
        }
    }
    rmdir(dir);
}

int main(void)
{
    test_buf();
    test_crypto_cmac();
    test_config_and_defaults();
    test_ipc();
    test_hal_and_mock();
    printf("test_core_hal: all tests passed\n");
    return 0;
}

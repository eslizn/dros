/* SPDX-License-Identifier: GPL-2.0-only */
#include "button_fsm.h"
#include "sys_ops.h"

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
	int steady_calls;
	int blink_calls;
	unsigned last_on_ms;
	unsigned last_off_ms;
	int arm_calls;
	int arm_rc;
	int reboot_calls;
	int log_calls;
} mock_ctx_t;

static void mock_steady(void *ctx)
{
	((mock_ctx_t *)ctx)->steady_calls++;
}

static void mock_blink(void *ctx, unsigned on_ms, unsigned off_ms)
{
	mock_ctx_t *m = (mock_ctx_t *)ctx;

	m->blink_calls++;
	m->last_on_ms = on_ms;
	m->last_off_ms = off_ms;
}

static int mock_arm(void *ctx)
{
	mock_ctx_t *m = (mock_ctx_t *)ctx;

	m->arm_calls++;
	return m->arm_rc;
}

static void mock_reboot(void *ctx)
{
	((mock_ctx_t *)ctx)->reboot_calls++;
}

static void mock_log(void *ctx, const char *msg)
{
	assert(msg != NULL && msg[0] != '\0');
	((mock_ctx_t *)ctx)->log_calls++;
}

static void init_mock(btn_fsm_t *fsm, mock_ctx_t *m)
{
	btn_ops_t ops = {
		.led_steady = mock_steady,
		.led_blink = mock_blink,
		.arm_factory_reset = mock_arm,
		.trigger_reboot = mock_reboot,
		.log_msg = mock_log,
	};

	memset(m, 0, sizeof(*m));
	btn_fsm_init(fsm, NULL, &ops, m);
}

static void write_file(const char *path, const char *content)
{
	FILE *fp = fopen(path, "w");

	assert(fp != NULL);
	assert(fputs(content, fp) >= 0);
	assert(fclose(fp) == 0);
}

static void read_file(const char *path, char *buf, size_t cap)
{
	FILE *fp = fopen(path, "r");
	size_t n;

	assert(fp != NULL);
	n = fread(buf, 1, cap - 1u, fp);
	buf[n] = '\0';
	assert(fclose(fp) == 0);
}

static void test_short_press_cancels(void)
{
	btn_fsm_t fsm;
	mock_ctx_t m;

	init_mock(&fsm, &m);
	assert(btn_fsm_next_timeout_ms(&fsm, 100u) == -1);

	btn_fsm_on_key(&fsm, BTN_KEY_RESTART, 1, 1000u);
	assert(fsm.state == BTN_HOLDING);
	assert(m.blink_calls == 1 && m.last_on_ms == 300u && m.last_off_ms == 300u);
	assert(btn_fsm_next_timeout_ms(&fsm, 3500u) == 2500);

	btn_fsm_on_tick(&fsm, 5999u);
	assert(fsm.state == BTN_HOLDING);
	assert(m.arm_calls == 0);

	btn_fsm_on_key(&fsm, BTN_KEY_RESTART, 0, 5999u);
	assert(fsm.state == BTN_IDLE);
	assert(m.steady_calls == 1);
	assert(m.arm_calls == 0 && m.reboot_calls == 0);
}

static void test_hold_arms_and_reboots_on_release(void)
{
	btn_fsm_t fsm;
	mock_ctx_t m;

	init_mock(&fsm, &m);
	btn_fsm_on_key(&fsm, BTN_KEY_RESTART, 1, 2000u);
	btn_fsm_on_tick(&fsm, 7000u);

	assert(fsm.state == BTN_ARMED);
	assert(m.arm_calls == 1);
	assert(m.blink_calls == 2 && m.last_on_ms == 50u && m.last_off_ms == 50u);
	assert(m.reboot_calls == 0);

	/* Still held at 5.1s -> must wait for release. */
	btn_fsm_on_tick(&fsm, 7100u);
	assert(fsm.state == BTN_ARMED);
	assert(m.arm_calls == 1);
	assert(m.reboot_calls == 0);
	assert(btn_fsm_next_timeout_ms(&fsm, 7100u) == 9900);

	/* Released at 5.8s -> immediate reboot. */
	btn_fsm_on_key(&fsm, BTN_KEY_RESTART, 0, 7800u);
	assert(fsm.state == BTN_REBOOTING);
	assert(m.reboot_calls == 1);
	assert(btn_fsm_next_timeout_ms(&fsm, 7900u) == -1);

	/* Further events are ignored. */
	btn_fsm_on_key(&fsm, BTN_KEY_RESTART, 0, 8000u);
	btn_fsm_on_tick(&fsm, 20000u);
	assert(m.reboot_calls == 1);
}

static void test_stuck_button_auto_reboots(void)
{
	btn_fsm_t fsm;
	mock_ctx_t m;

	init_mock(&fsm, &m);
	btn_fsm_on_key(&fsm, BTN_KEY_RESTART, 1, 1000u);
	btn_fsm_on_tick(&fsm, 6000u);
	assert(fsm.state == BTN_ARMED && m.reboot_calls == 0);

	btn_fsm_on_tick(&fsm, 15999u);
	assert(fsm.state == BTN_ARMED && m.reboot_calls == 0);

	btn_fsm_on_tick(&fsm, 16000u);
	assert(fsm.state == BTN_REBOOTING && m.reboot_calls == 1);

	btn_fsm_on_tick(&fsm, 25000u);
	btn_fsm_on_key(&fsm, BTN_KEY_RESTART, 0, 25000u);
	assert(m.reboot_calls == 1);
}

static void test_noise_events_ignored(void)
{
	btn_fsm_t fsm;
	mock_ctx_t m;

	init_mock(&fsm, &m);
	/* Stray release in IDLE and unrelated keys (KEY_RFKILL=247, KEY_WPS_BUTTON=0x211). */
	btn_fsm_on_key(&fsm, BTN_KEY_RESTART, 0, 100u);
	btn_fsm_on_key(&fsm, 247u, 1, 200u);
	btn_fsm_on_key(&fsm, 0x211u, 1, 300u);
	btn_fsm_on_key(&fsm, BTN_KEY_RESTART, 2, 400u);
	assert(fsm.state == BTN_IDLE && m.blink_calls == 0 && m.steady_calls == 0);

	/* Repeat event during hold does not reset press timestamp. */
	btn_fsm_on_key(&fsm, BTN_KEY_RESTART, 1, 1000u);
	btn_fsm_on_key(&fsm, BTN_KEY_RESTART, 2, 4000u);
	btn_fsm_on_tick(&fsm, 6000u);
	assert(fsm.state == BTN_ARMED && m.arm_calls == 1);
}

static void test_arm_failure_refuses_reboot(void)
{
	btn_fsm_t fsm;
	mock_ctx_t m;

	init_mock(&fsm, &m);
	m.arm_rc = -ENODEV;

	btn_fsm_on_key(&fsm, BTN_KEY_RESTART, 1, 1000u);
	btn_fsm_on_tick(&fsm, 6000u);
	assert(fsm.state == BTN_IDLE);
	assert(m.arm_calls == 1);
	assert(m.steady_calls == 1);
	assert(m.reboot_calls == 0);

	btn_fsm_on_key(&fsm, BTN_KEY_RESTART, 0, 6200u);
	assert(fsm.state == BTN_IDLE && m.reboot_calls == 0);
}

static void join_path(char *dst, size_t cap, const char *base, const char *leaf)
{
	int n = snprintf(dst, cap, "%s/%s", base, leaf);

	assert(n >= 0 && (size_t)n < cap);
}

static void test_sysfs_led_and_arm_helpers(void)
{
	char tmpl[] = "/tmp/dros-btn-test-XXXXXX";
	char *root = mkdtemp(tmpl);
	char leds_dir[PATH_MAX];
	char status_dir[PATH_MAX];
	char power_dir[PATH_MAX];
	char ov_dir[PATH_MAX];
	char path[PATH_MAX];
	char found[PATH_MAX];
	char buf[64];
	struct stat st;

	assert(root != NULL);

	join_path(leds_dir, sizeof(leds_dir), root, "leds");
	join_path(status_dir, sizeof(status_dir), leds_dir, "green:status");
	join_path(power_dir, sizeof(power_dir), leds_dir, "blue:power");
	join_path(ov_dir, sizeof(ov_dir), root, "overlay");
	assert(mkdir(leds_dir, 0755) == 0);
	assert(mkdir(ov_dir, 0755) == 0);

	/* Empty leds dir -> -ENOENT. */
	assert(btn_find_power_led(leds_dir, found, sizeof(found)) == -ENOENT);

	/* Fallback to :status when :power absent. */
	assert(mkdir(status_dir, 0755) == 0);
	assert(btn_find_power_led(leds_dir, found, sizeof(found)) == 0);
	assert(strcmp(found, status_dir) == 0);

	/* Prefer :power over :status. */
	assert(mkdir(power_dir, 0755) == 0);
	assert(btn_find_power_led(leds_dir, found, sizeof(found)) == 0);
	assert(strcmp(found, power_dir) == 0);

	join_path(path, sizeof(path), power_dir, "trigger");
	write_file(path, "heartbeat");
	join_path(path, sizeof(path), power_dir, "max_brightness");
	write_file(path, "127\n");
	join_path(path, sizeof(path), power_dir, "brightness");
	write_file(path, "0");
	join_path(path, sizeof(path), power_dir, "delay_on");
	write_file(path, "0");
	join_path(path, sizeof(path), power_dir, "delay_off");
	write_file(path, "0");

	assert(btn_led_set_steady(power_dir) == 0);
	join_path(path, sizeof(path), power_dir, "trigger");
	read_file(path, buf, sizeof(buf));
	assert(strcmp(buf, "none") == 0);
	join_path(path, sizeof(path), power_dir, "brightness");
	read_file(path, buf, sizeof(buf));
	assert(strcmp(buf, "127") == 0);

	assert(btn_led_set_blink(power_dir, 50u, 50u) == 0);
	join_path(path, sizeof(path), power_dir, "trigger");
	read_file(path, buf, sizeof(buf));
	assert(strcmp(buf, "timer") == 0);
	join_path(path, sizeof(path), power_dir, "delay_on");
	read_file(path, buf, sizeof(buf));
	assert(strcmp(buf, "50") == 0);
	join_path(path, sizeof(path), power_dir, "delay_off");
	read_file(path, buf, sizeof(buf));
	assert(strcmp(buf, "50") == 0);

	/* Reject non-UBIFS dir when require_ubifs=true. */
	assert(btn_arm_factory_reset(ov_dir, true) == -ENODEV);
	join_path(path, sizeof(path), ov_dir, ".factory-reset");
	assert(stat(path, &st) != 0);

	/* Create flag with mode 0600 when require_ubifs=false. */
	assert(btn_arm_factory_reset(ov_dir, false) == 0);
	assert(stat(path, &st) == 0);
	assert((st.st_mode & 0777) == 0600);

	/* Clean up temporary directory. */
	assert(unlink(path) == 0);
	join_path(path, sizeof(path), power_dir, "trigger");
	assert(unlink(path) == 0);
	join_path(path, sizeof(path), power_dir, "max_brightness");
	assert(unlink(path) == 0);
	join_path(path, sizeof(path), power_dir, "brightness");
	assert(unlink(path) == 0);
	join_path(path, sizeof(path), power_dir, "delay_on");
	assert(unlink(path) == 0);
	join_path(path, sizeof(path), power_dir, "delay_off");
	assert(unlink(path) == 0);
	assert(rmdir(power_dir) == 0);
	assert(rmdir(status_dir) == 0);
	assert(rmdir(leds_dir) == 0);
	assert(rmdir(ov_dir) == 0);
	assert(rmdir(root) == 0);
}

int main(void)
{
	test_short_press_cancels();
	test_hold_arms_and_reboots_on_release();
	test_stuck_button_auto_reboots();
	test_noise_events_ignored();
	test_arm_failure_refuses_reboot();
	test_sysfs_led_and_arm_helpers();
	puts("test_router_buttons: PASS");
	return 0;
}

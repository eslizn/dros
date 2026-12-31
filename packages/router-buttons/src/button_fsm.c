/* SPDX-License-Identifier: GPL-2.0-only */
#include "button_fsm.h"

#include <limits.h>
#include <stddef.h>

static void emit_log(const btn_fsm_t *fsm, const char *msg)
{
	if (fsm->ops.log_msg)
		fsm->ops.log_msg(fsm->ctx, msg);
}

static void emit_steady(const btn_fsm_t *fsm)
{
	if (fsm->ops.led_steady)
		fsm->ops.led_steady(fsm->ctx);
}

static void emit_blink(const btn_fsm_t *fsm, unsigned on_ms, unsigned off_ms)
{
	if (fsm->ops.led_blink)
		fsm->ops.led_blink(fsm->ctx, on_ms, off_ms);
}

static void enter_rebooting(btn_fsm_t *fsm)
{
	fsm->state = BTN_REBOOTING;
	emit_log(fsm, "initiating reboot for factory reset");
	if (fsm->ops.trigger_reboot)
		fsm->ops.trigger_reboot(fsm->ctx);
}

void btn_fsm_default_config(btn_config_t *cfg)
{
	if (!cfg)
		return;
	cfg->hold_reset_ms = 5000u;
	cfg->auto_reboot_ms = 15000u;
	cfg->slow_blink_ms = 300u;
	cfg->fast_blink_ms = 50u;
}

void btn_fsm_init(btn_fsm_t *fsm, const btn_config_t *cfg, const btn_ops_t *ops, void *ctx)
{
	if (!fsm)
		return;
	fsm->state = BTN_IDLE;
	fsm->press_ms = 0u;
	if (cfg)
		fsm->cfg = *cfg;
	else
		btn_fsm_default_config(&fsm->cfg);
	if (ops) {
		fsm->ops = *ops;
	} else {
		fsm->ops.led_steady = NULL;
		fsm->ops.led_blink = NULL;
		fsm->ops.arm_factory_reset = NULL;
		fsm->ops.trigger_reboot = NULL;
		fsm->ops.log_msg = NULL;
	}
	fsm->ctx = ctx;
}

void btn_fsm_on_key(btn_fsm_t *fsm, unsigned code, int value, uint64_t now_ms)
{
	if (!fsm || code != BTN_KEY_RESTART || value == 2)
		return;
	if (fsm->state == BTN_REBOOTING)
		return;

	if (value == 1) {
		if (fsm->state == BTN_IDLE) {
			fsm->press_ms = now_ms;
			fsm->state = BTN_HOLDING;
			emit_blink(fsm, fsm->cfg.slow_blink_ms, fsm->cfg.slow_blink_ms);
			emit_log(fsm, "reset button pressed; hold 5s for factory reset");
		}
		return;
	}

	if (value == 0) {
		if (fsm->state == BTN_HOLDING) {
			fsm->state = BTN_IDLE;
			emit_steady(fsm);
			emit_log(fsm, "reset button released before threshold; cancelled");
		} else if (fsm->state == BTN_ARMED) {
			/* Keep fast blink active while reboot tears down userspace. */
			enter_rebooting(fsm);
		}
	}
}

void btn_fsm_on_tick(btn_fsm_t *fsm, uint64_t now_ms)
{
	uint64_t elapsed;

	if (!fsm || fsm->state == BTN_IDLE || fsm->state == BTN_REBOOTING)
		return;

	elapsed = (now_ms >= fsm->press_ms) ? (now_ms - fsm->press_ms) : 0u;

	if (fsm->state == BTN_HOLDING && elapsed >= fsm->cfg.hold_reset_ms) {
		int rc = -1;

		if (fsm->ops.arm_factory_reset)
			rc = fsm->ops.arm_factory_reset(fsm->ctx);
		if (rc == 0) {
			fsm->state = BTN_ARMED;
			emit_blink(fsm, fsm->cfg.fast_blink_ms, fsm->cfg.fast_blink_ms);
			emit_log(fsm, "factory reset armed; release button to reboot");
		} else {
			fsm->state = BTN_IDLE;
			emit_steady(fsm);
			emit_log(fsm, "refusing factory reset: failed to arm overlay flag");
		}
		return;
	}

	if (fsm->state == BTN_ARMED && elapsed >= fsm->cfg.auto_reboot_ms)
		enter_rebooting(fsm);
}

int btn_fsm_next_timeout_ms(const btn_fsm_t *fsm, uint64_t now_ms)
{
	uint64_t elapsed;
	uint64_t target;
	uint64_t rem;

	if (!fsm)
		return -1;
	if (fsm->state == BTN_HOLDING)
		target = fsm->cfg.hold_reset_ms;
	else if (fsm->state == BTN_ARMED)
		target = fsm->cfg.auto_reboot_ms;
	else
		return -1;

	elapsed = (now_ms >= fsm->press_ms) ? (now_ms - fsm->press_ms) : 0u;
	if (elapsed >= target)
		return 0;
	rem = target - elapsed;
	if (rem > (uint64_t)INT_MAX)
		return INT_MAX;
	return (int)rem;
}

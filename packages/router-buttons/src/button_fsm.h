/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ROUTER_BUTTON_FSM_H
#define ROUTER_BUTTON_FSM_H

#include <stdint.h>

#define BTN_KEY_RESTART 0x198u

typedef enum {
	BTN_IDLE = 0,
	BTN_HOLDING,
	BTN_ARMED,
	BTN_REBOOTING,
} btn_state_t;

typedef struct {
	uint64_t hold_reset_ms;
	uint64_t auto_reboot_ms;
	unsigned slow_blink_ms;
	unsigned fast_blink_ms;
} btn_config_t;

typedef struct {
	void (*led_steady)(void *ctx);
	void (*led_blink)(void *ctx, unsigned delay_on_ms, unsigned delay_off_ms);
	int (*arm_factory_reset)(void *ctx);
	void (*trigger_reboot)(void *ctx);
	void (*log_msg)(void *ctx, const char *msg);
} btn_ops_t;

typedef struct {
	btn_state_t state;
	uint64_t press_ms;
	btn_config_t cfg;
	btn_ops_t ops;
	void *ctx;
} btn_fsm_t;

void btn_fsm_default_config(btn_config_t *cfg);
void btn_fsm_init(btn_fsm_t *fsm, const btn_config_t *cfg, const btn_ops_t *ops, void *ctx);
void btn_fsm_on_key(btn_fsm_t *fsm, unsigned code, int value, uint64_t now_ms);
void btn_fsm_on_tick(btn_fsm_t *fsm, uint64_t now_ms);
int btn_fsm_next_timeout_ms(const btn_fsm_t *fsm, uint64_t now_ms);

#endif /* ROUTER_BUTTON_FSM_H */

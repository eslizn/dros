/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ROUTER_BUTTON_SYS_OPS_H
#define ROUTER_BUTTON_SYS_OPS_H

#include <stdbool.h>
#include <stddef.h>

#ifndef UBIFS_SUPER_MAGIC
#define UBIFS_SUPER_MAGIC 0x24051905u
#endif

int btn_find_power_led(const char *leds_dir, char *out_path, size_t out_cap);
int btn_led_set_steady(const char *led_path);
int btn_led_set_blink(const char *led_path, unsigned delay_on_ms, unsigned delay_off_ms);
int btn_arm_factory_reset(const char *overlay_dir, bool require_ubifs);
void btn_trigger_reboot(void);

#endif /* ROUTER_BUTTON_SYS_OPS_H */

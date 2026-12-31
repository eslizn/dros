/* SPDX-License-Identifier: GPL-2.0-only */
#include "button_fsm.h"
#include "sys_ops.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define INPUT_DIR "/dev/input"
#define LEDS_DIR "/sys/class/leds"
#define OVERLAY_DIR "/run/overlay"
#define MAX_INPUT_FDS 8u

#define BITS_PER_LONG (sizeof(unsigned long) * 8u)
#define NLONGS(nbits) (((nbits) + BITS_PER_LONG - 1u) / BITS_PER_LONG)

typedef struct {
	char led_path[PATH_MAX];
	bool has_led;
} app_ctx_t;

static volatile sig_atomic_t g_stop = 0;

static void handle_signal(int signo)
{
	(void)signo;
	g_stop = 1;
}

static bool test_bit(unsigned bit, const unsigned long *arr)
{
	return (arr[bit / BITS_PER_LONG] & (1UL << (bit % BITS_PER_LONG))) != 0u;
}

static uint64_t monotonic_ms(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0u;
	return ((uint64_t)ts.tv_sec * 1000u) + ((uint64_t)ts.tv_nsec / 1000000u);
}

static void op_log(void *ctx, const char *msg)
{
	(void)ctx;
	fprintf(stderr, "router-buttond: %s\n", msg);
}

static void op_led_steady(void *ctx)
{
	app_ctx_t *app = (app_ctx_t *)ctx;
	int rc;

	if (!app || !app->has_led)
		return;
	rc = btn_led_set_steady(app->led_path);
	if (rc < 0)
		fprintf(stderr, "router-buttond: led steady failed on %s: %s\n",
			app->led_path, strerror(-rc));
}

static void op_led_blink(void *ctx, unsigned on_ms, unsigned off_ms)
{
	app_ctx_t *app = (app_ctx_t *)ctx;
	int rc;

	if (!app || !app->has_led)
		return;
	rc = btn_led_set_blink(app->led_path, on_ms, off_ms);
	if (rc < 0)
		fprintf(stderr, "router-buttond: led blink failed on %s: %s\n",
			app->led_path, strerror(-rc));
}

static int op_arm_reset(void *ctx)
{
	int rc;

	(void)ctx;
	rc = btn_arm_factory_reset(OVERLAY_DIR, true);
	if (rc < 0)
		fprintf(stderr, "router-buttond: arm %s/.factory-reset failed: %s\n",
			OVERLAY_DIR, strerror(-rc));
	return rc;
}

static void op_reboot(void *ctx)
{
	(void)ctx;
	btn_trigger_reboot();
}

static int filter_event_dev(const struct dirent *ent)
{
	return strncmp(ent->d_name, "event", 5) == 0;
}

static bool has_restart_key(int fd)
{
	unsigned long ev_bits[NLONGS(EV_MAX + 1u)];
	unsigned long key_bits[NLONGS(KEY_MAX + 1u)];

	memset(ev_bits, 0, sizeof(ev_bits));
	memset(key_bits, 0, sizeof(key_bits));

	if (ioctl(fd, EVIOCGBIT(0, sizeof(ev_bits)), ev_bits) < 0)
		return false;
	if (!test_bit(EV_KEY, ev_bits))
		return false;
	if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key_bits)), key_bits) < 0)
		return false;
	return test_bit(KEY_RESTART, key_bits);
}

static size_t open_restart_devices(struct pollfd *pfds, size_t max_fds)
{
	struct dirent **namelist = NULL;
	int count;
	int i;
	size_t nfds = 0;

	count = scandir(INPUT_DIR, &namelist, filter_event_dev, alphasort);
	if (count < 0)
		return 0;

	for (i = 0; i < count; i++) {
		char dev_path[PATH_MAX];
		int fd;
		int n;

		if (nfds >= max_fds) {
			free(namelist[i]);
			continue;
		}
		n = snprintf(dev_path, sizeof(dev_path), "%s/%s", INPUT_DIR, namelist[i]->d_name);
		if (n < 0 || (size_t)n >= sizeof(dev_path)) {
			free(namelist[i]);
			continue;
		}
		fd = open(dev_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd >= 0) {
			if (has_restart_key(fd)) {
				fprintf(stderr, "router-buttond: watching %s for KEY_RESTART\n",
					dev_path);
				pfds[nfds].fd = fd;
				pfds[nfds].events = POLLIN;
				pfds[nfds].revents = 0;
				nfds++;
			} else {
				(void)close(fd);
			}
		}
		free(namelist[i]);
	}
	free(namelist);
	return nfds;
}

static void close_all_fds(struct pollfd *pfds, size_t nfds)
{
	size_t i;

	for (i = 0; i < nfds; i++) {
		if (pfds[i].fd >= 0) {
			(void)close(pfds[i].fd);
			pfds[i].fd = -1;
		}
	}
}

int main(void)
{
	app_ctx_t app;
	btn_ops_t ops;
	btn_fsm_t fsm;
	struct pollfd pfds[MAX_INPUT_FDS];
	struct sigaction sa;
	size_t nfds;

	(void)setvbuf(stderr, NULL, _IOLBF, 0);
	(void)signal(SIGPIPE, SIG_IGN);

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = handle_signal;
	(void)sigemptyset(&sa.sa_mask);
	(void)sigaction(SIGTERM, &sa, NULL);
	(void)sigaction(SIGINT, &sa, NULL);

	memset(&app, 0, sizeof(app));
	if (btn_find_power_led(LEDS_DIR, app.led_path, sizeof(app.led_path)) == 0) {
		app.has_led = true;
		fprintf(stderr, "router-buttond: using power LED %s\n", app.led_path);
		op_led_steady(&app);
	}

	nfds = open_restart_devices(pfds, MAX_INPUT_FDS);
	if (nfds == 0) {
		fprintf(stderr, "router-buttond: no KEY_RESTART input device found; exiting\n");
		return 0;
	}

	memset(&ops, 0, sizeof(ops));
	ops.led_steady = op_led_steady;
	ops.led_blink = op_led_blink;
	ops.arm_factory_reset = op_arm_reset;
	ops.trigger_reboot = op_reboot;
	ops.log_msg = op_log;
	btn_fsm_init(&fsm, NULL, &ops, &app);

	while (!g_stop && nfds > 0 && fsm.state != BTN_REBOOTING) {
		uint64_t now = monotonic_ms();
		int timeout = btn_fsm_next_timeout_ms(&fsm, now);
		int ready = poll(pfds, (nfds_t)nfds, timeout);
		size_t i = 0;

		if (ready < 0) {
			if (errno == EINTR)
				continue;
			fprintf(stderr, "router-buttond: poll failed: %s\n", strerror(errno));
			close_all_fds(pfds, nfds);
			return 1;
		}

		while (i < nfds) {
			bool drop_fd = false;

			if (pfds[i].revents & POLLIN) {
				for (;;) {
					struct input_event ev;
					ssize_t n = read(pfds[i].fd, &ev, sizeof(ev));

					if (n == (ssize_t)sizeof(ev)) {
						if (ev.type == EV_KEY)
							btn_fsm_on_key(&fsm, ev.code, ev.value,
								       monotonic_ms());
						if (fsm.state == BTN_REBOOTING)
							break;
						continue;
					}
					if (n < 0 && errno == EINTR)
						continue;
					if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
						break;
					drop_fd = true;
					break;
				}
			}
			if (pfds[i].revents & (POLLERR | POLLHUP | POLLNVAL))
				drop_fd = true;

			if (drop_fd) {
				(void)close(pfds[i].fd);
				pfds[i] = pfds[nfds - 1u];
				nfds--;
				continue;
			}
			i++;
		}

		btn_fsm_on_tick(&fsm, monotonic_ms());
	}

	if (fsm.state == BTN_HOLDING)
		op_led_steady(&app);
	close_all_fds(pfds, nfds);
	return 0;
}

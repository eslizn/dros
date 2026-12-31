/* SPDX-License-Identifier: GPL-2.0-only */
#include "sys_ops.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/reboot.h>
#include <sys/statfs.h>
#include <sys/wait.h>
#include <unistd.h>

static int write_all_file(const char *path, const char *data)
{
	size_t len;
	size_t off = 0;
	int fd;
	int rc = 0;

	if (!path || !data)
		return -EINVAL;
	fd = open(path, O_WRONLY | O_TRUNC | O_CLOEXEC);
	if (fd < 0)
		return -errno;
	len = strlen(data);
	while (off < len) {
		ssize_t n = write(fd, data + off, len - off);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			rc = -errno;
			break;
		}
		off += (size_t)n;
	}
	if (close(fd) < 0 && rc == 0)
		rc = -errno;
	return rc;
}

static int read_trimmed_file(const char *path, char *buf, size_t cap)
{
	int fd;
	ssize_t n;

	if (!path || !buf || cap < 2)
		return -EINVAL;
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -errno;
	do {
		n = read(fd, buf, cap - 1u);
	} while (n < 0 && errno == EINTR);
	if (n < 0) {
		int err = -errno;

		(void)close(fd);
		return err;
	}
	(void)close(fd);
	buf[n] = '\0';
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' ||
			 buf[n - 1] == ' ' || buf[n - 1] == '\t')) {
		buf[--n] = '\0';
	}
	return (n > 0) ? 0 : -ENODATA;
}

static bool has_exact_or_suffix(const char *name, const char *func, const char *suffix)
{
	size_t name_len = strlen(name);
	size_t suffix_len = strlen(suffix);

	if (strcmp(name, func) == 0)
		return true;
	return name_len > suffix_len &&
	       strcmp(name + name_len - suffix_len, suffix) == 0;
}

int btn_find_power_led(const char *leds_dir, char *out_path, size_t out_cap)
{
	DIR *dir;
	struct dirent *ent;
	char best_name[256];
	int best_prio = 0;
	int n;

	if (!leds_dir || !out_path || out_cap == 0)
		return -EINVAL;

	dir = opendir(leds_dir);
	if (!dir)
		return -errno;

	best_name[0] = '\0';
	while ((ent = readdir(dir)) != NULL) {
		int prio = 0;
		size_t namelen;

		if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
			continue;
		if (has_exact_or_suffix(ent->d_name, "power", ":power"))
			prio = 2;
		else if (has_exact_or_suffix(ent->d_name, "status", ":status"))
			prio = 1;
		else
			continue;

		namelen = strlen(ent->d_name);
		if (namelen >= sizeof(best_name))
			continue;

		if (prio > best_prio ||
		    (prio == best_prio && strcmp(ent->d_name, best_name) < 0)) {
			best_prio = prio;
			memcpy(best_name, ent->d_name, namelen + 1u);
		}
	}
	closedir(dir);

	if (best_prio == 0)
		return -ENOENT;

	n = snprintf(out_path, out_cap, "%s/%s", leds_dir, best_name);
	if (n < 0 || (size_t)n >= out_cap)
		return -ENAMETOOLONG;
	return 0;
}

static int join_led_attr(const char *led_path, const char *attr, char *buf, size_t cap)
{
	int n = snprintf(buf, cap, "%s/%s", led_path, attr);

	if (n < 0 || (size_t)n >= cap)
		return -ENAMETOOLONG;
	return 0;
}

int btn_led_set_steady(const char *led_path)
{
	char attr_path[PATH_MAX];
	char max_buf[32];
	int rc;

	if (!led_path || led_path[0] == '\0')
		return 0;

	rc = join_led_attr(led_path, "trigger", attr_path, sizeof(attr_path));
	if (rc < 0)
		return rc;
	rc = write_all_file(attr_path, "none");
	if (rc < 0)
		return rc;

	rc = join_led_attr(led_path, "max_brightness", attr_path, sizeof(attr_path));
	if (rc < 0)
		return rc;
	if (read_trimmed_file(attr_path, max_buf, sizeof(max_buf)) < 0)
		strcpy(max_buf, "255");

	rc = join_led_attr(led_path, "brightness", attr_path, sizeof(attr_path));
	if (rc < 0)
		return rc;
	return write_all_file(attr_path, max_buf);
}

int btn_led_set_blink(const char *led_path, unsigned delay_on_ms, unsigned delay_off_ms)
{
	char attr_path[PATH_MAX];
	char val_buf[32];
	int n;
	int rc;

	if (!led_path || led_path[0] == '\0')
		return 0;

	rc = join_led_attr(led_path, "trigger", attr_path, sizeof(attr_path));
	if (rc < 0)
		return rc;
	rc = write_all_file(attr_path, "timer");
	if (rc < 0)
		return rc;

	n = snprintf(val_buf, sizeof(val_buf), "%u", delay_on_ms);
	if (n < 0 || (size_t)n >= sizeof(val_buf))
		return -EINVAL;
	rc = join_led_attr(led_path, "delay_on", attr_path, sizeof(attr_path));
	if (rc < 0)
		return rc;
	rc = write_all_file(attr_path, val_buf);
	if (rc < 0)
		return rc;

	n = snprintf(val_buf, sizeof(val_buf), "%u", delay_off_ms);
	if (n < 0 || (size_t)n >= sizeof(val_buf))
		return -EINVAL;
	rc = join_led_attr(led_path, "delay_off", attr_path, sizeof(attr_path));
	if (rc < 0)
		return rc;
	return write_all_file(attr_path, val_buf);
}

int btn_arm_factory_reset(const char *overlay_dir, bool require_ubifs)
{
	char flag_path[PATH_MAX];
	struct statfs sfs;
	int fd;
	int dir_fd;
	int n;
	int rc = 0;

	if (!overlay_dir || overlay_dir[0] == '\0')
		return -EINVAL;

	if (require_ubifs) {
		if (statfs(overlay_dir, &sfs) < 0)
			return -errno;
		if ((unsigned long)sfs.f_type != (unsigned long)UBIFS_SUPER_MAGIC)
			return -ENODEV;
	}

	n = snprintf(flag_path, sizeof(flag_path), "%s/.factory-reset", overlay_dir);
	if (n < 0 || (size_t)n >= sizeof(flag_path))
		return -ENAMETOOLONG;

	fd = open(flag_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0)
		return -errno;
	if (fsync(fd) < 0)
		rc = -errno;
	if (close(fd) < 0 && rc == 0)
		rc = -errno;
	if (rc < 0)
		return rc;

	dir_fd = open(overlay_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dir_fd < 0)
		return -errno;
	if (fsync(dir_fd) < 0)
		rc = -errno;
	if (close(dir_fd) < 0 && rc == 0)
		rc = -errno;
	if (rc < 0)
		return rc;

	sync();
	return 0;
}

static bool spawn_reboot_cmd(const char *path, const char *arg0, const char *arg1)
{
	pid_t pid;
	int status = 0;

	if (access(path, X_OK) != 0)
		return false;

	pid = fork();
	if (pid < 0)
		return false;
	if (pid == 0) {
		if (arg1)
			execl(path, arg0, arg1, (char *)NULL);
		else
			execl(path, arg0, (char *)NULL);
		_exit(127);
	}
	while (waitpid(pid, &status, 0) < 0) {
		if (errno != EINTR)
			return false;
	}
	return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

void btn_trigger_reboot(void)
{
	sync();
	if (spawn_reboot_cmd("/usr/bin/systemctl", "systemctl", "reboot"))
		return;
	if (spawn_reboot_cmd("/bin/systemctl", "systemctl", "reboot"))
		return;
	if (spawn_reboot_cmd("/usr/sbin/reboot", "reboot", NULL))
		return;
	if (spawn_reboot_cmd("/sbin/reboot", "reboot", NULL))
		return;
	sync();
	(void)reboot(RB_AUTOBOOT);
}

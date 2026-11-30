#include "tablet.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/hidraw.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "log.h"
#include "protocol.h"

static bool read_line(const char *path, char *buf, size_t len)
{
	FILE *f = fopen(path, "r");
	if (!f)
		return false;
	bool ok = fgets(buf, (int)len, f) != NULL;
	fclose(f);
	if (ok)
		buf[strcspn(buf, "\n")] = '\0';
	return ok;
}

static void parent_dir(char *path)
{
	char *slash = strrchr(path, '/');
	if (slash && slash != path)
		*slash = '\0';
}

/* Does the report descriptor declare a feature report with this id? */
static bool declares_feature_report(int fd, uint8_t want_id)
{
	int size = 0;
	struct hidraw_report_descriptor desc;

	if (ioctl(fd, HIDIOCGRDESCSIZE, &size) < 0 || size <= 0)
		return false;
	desc.size = (uint32_t)size;
	if (ioctl(fd, HIDIOCGRDESC, &desc) < 0)
		return false;

	unsigned report_id = 0;
	for (uint32_t i = 0; i < desc.size;) {
		uint8_t prefix = desc.value[i];
		if (prefix == 0xfe) { /* long item */
			if (i + 1 >= desc.size)
				break;
			i += 3u + desc.value[i + 1];
			continue;
		}
		uint32_t len = prefix & 0x03;
		if (len == 3)
			len = 4;
		if (i + len >= desc.size)
			break;
		uint8_t tag = prefix & 0xfc;
		if (tag == 0x84 && len >= 1) /* Global: Report ID */
			report_id = desc.value[i + 1];
		else if (tag == 0xb0 && report_id == want_id) /* Main: Feature */
			return true;
		i += 1 + len;
	}
	return false;
}

enum tablet_open_result tablet_open(struct tablet *t)
{
	char usb_dev[PATH_MAX] = "";
	bool denied = false;

	memset(t, 0, sizeof(*t));
	for (int i = 0; i < TABLET_MAX_NODES; i++)
		t->fd[i] = -1;

	DIR *dir = opendir("/sys/class/hidraw");
	if (!dir)
		return TABLET_NOT_FOUND;

	struct dirent *de;
	while ((de = readdir(dir)) && t->n < TABLET_MAX_NODES) {
		if (strncmp(de->d_name, "hidraw", 6) != 0)
			continue;

		/* .../<usb dev>/<usb iface>/0003:08F2:6811.000N */
		char link[PATH_MAX], hid_dev[PATH_MAX];
		snprintf(link, sizeof(link), "/sys/class/hidraw/%s/device", de->d_name);
		if (!realpath(link, hid_dev))
			continue;

		unsigned bus, vid, pid, seq;
		const char *base = strrchr(hid_dev, '/');
		if (!base || sscanf(base + 1, "%x:%x:%x.%x", &bus, &vid, &pid, &seq) != 4)
			continue;
		if (bus != 0x03 || vid != TABLET_VID || pid != TABLET_PID)
			continue;

		char iface_dir[PATH_MAX], this_dev[PATH_MAX], path[PATH_MAX + 32], val[128];
		snprintf(iface_dir, sizeof(iface_dir), "%s", hid_dev);
		parent_dir(iface_dir);
		snprintf(this_dev, sizeof(this_dev), "%s", iface_dir);
		parent_dir(this_dev);

		/* Only drive one tablet: the first one found. */
		if (usb_dev[0] && strcmp(usb_dev, this_dev) != 0)
			continue;

		char node[32];
		snprintf(node, sizeof(node), "/dev/%.24s", de->d_name);
		int fd = open(node, O_RDWR | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0) {
			if (errno == EACCES || errno == EPERM)
				denied = true;
			log_debug("cannot open %s: %s", node, strerror(errno));
			continue;
		}

		if (!usb_dev[0]) {
			snprintf(usb_dev, sizeof(usb_dev), "%s", this_dev);
			snprintf(path, sizeof(path), "%s/product", this_dev);
			if (!read_line(path, t->name, sizeof(t->name)))
				snprintf(t->name, sizeof(t->name), "Tablet %04x:%04x", vid, pid);
			snprintf(path, sizeof(path), "%s/bcdDevice", this_dev);
			if (read_line(path, val, sizeof(val)))
				t->version = (uint16_t)strtoul(val, NULL, 16);
		}

		int k = t->n++;
		t->fd[k] = fd;
		snprintf(t->node[k], sizeof(t->node[k]), "%s", node);
		snprintf(path, sizeof(path), "%s/bInterfaceNumber", iface_dir);
		t->iface[k] = read_line(path, val, sizeof(val)) ? (int)strtol(val, NULL, 16) : -1;
		t->has_mode_report[k] = declares_feature_report(fd, T501_MODE_REPORT_ID);
	}
	closedir(dir);

	if (t->n > 0)
		return TABLET_OK;
	return denied ? TABLET_NO_ACCESS : TABLET_NOT_FOUND;
}

void tablet_close(struct tablet *t)
{
	for (int i = 0; i < t->n; i++)
		if (t->fd[i] >= 0)
			close(t->fd[i]);
	t->n = 0;
}

int tablet_enable_full_area(struct tablet *t)
{
	int ok = 0;

	for (int i = 0; i < t->n; i++) {
		if (!t->has_mode_report[i])
			continue;
		if (ioctl(t->fd[i], HIDIOCSFEATURE(sizeof(T501_DRIVER_MODE_CMD)),
			  T501_DRIVER_MODE_CMD) < 0) {
			log_error("enabling full-area mode via %s failed: %s", t->node[i],
				  strerror(errno));
			continue;
		}
		log_debug("full-area mode enabled via %s (interface %d)", t->node[i], t->iface[i]);
		ok++;
	}
	return ok ? 0 : -1;
}

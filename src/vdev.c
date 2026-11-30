#include "vdev.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/uinput.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "log.h"
#include "protocol.h"

#define MAX_FRAME 32

struct frame {
	struct input_event ev[MAX_FRAME];
	int n;
};

static void put(struct frame *f, int type, int code, int value)
{
	if (f->n == MAX_FRAME)
		return;
	struct input_event *e = &f->ev[f->n++];
	memset(e, 0, sizeof(*e));
	e->type = (unsigned short)type;
	e->code = (unsigned short)code;
	e->value = value;
}

static void flush(int fd, struct frame *f)
{
	if (fd < 0 || f->n == 0) {
		f->n = 0;
		return;
	}
	put(f, EV_SYN, SYN_REPORT, 0);
	size_t len = sizeof(f->ev[0]) * (size_t)f->n;
	if (write(fd, f->ev, len) != (ssize_t)len)
		log_error("uinput write failed: %s", strerror(errno));
	f->n = 0;
}

/* In mouse mode the "pen" device is an absolute mouse: translate tool events. */
static void put_pen(const struct vdev *v, struct frame *f, int type, int code, int value)
{
	if (v->cfg->mode == MODE_MOUSE) {
		if (type == EV_ABS && code != ABS_X && code != ABS_Y)
			return;
		if (type == EV_KEY) {
			switch (code) {
			case BTN_TOUCH:
				code = BTN_LEFT;
				break;
			case BTN_STYLUS:
				code = BTN_RIGHT;
				break;
			case BTN_STYLUS2:
			case BTN_STYLUS3:
				code = BTN_MIDDLE;
				break;
			default: /* BTN_TOOL_PEN */
				return;
			}
		}
	}
	put(f, type, code, value);
}

static int abs_setup(int fd, int code, int min, int max, int res)
{
	struct uinput_abs_setup a;
	memset(&a, 0, sizeof(a));
	a.code = (uint16_t)code;
	a.absinfo.minimum = min;
	a.absinfo.maximum = max;
	a.absinfo.resolution = res;
	return ioctl(fd, UI_ABS_SETUP, &a);
}

static int dev_setup(int fd, const char *name, uint16_t version)
{
	struct uinput_setup s;
	memset(&s, 0, sizeof(s));
	s.id.bustype = BUS_USB;
	s.id.vendor = TABLET_VID;
	s.id.product = TABLET_PID;
	s.id.version = version;
	snprintf(s.name, sizeof(s.name), "%s", name);
	if (ioctl(fd, UI_DEV_SETUP, &s) < 0)
		return -1;
	return ioctl(fd, UI_DEV_CREATE);
}

static int create_pen(const struct config *cfg, const char *name, uint16_t version)
{
	int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return -1;

	double w_mm, h_mm;
	config_active_size_mm(cfg, &w_mm, &h_mm);
	int xres = (int)lround(PEN_AXIS_MAX / w_mm);
	int yres = (int)lround(PEN_AXIS_MAX / h_mm);

	bool mouse = cfg->mode == MODE_MOUSE;
	static const int pen_keys[] = { BTN_TOOL_PEN, BTN_TOUCH, BTN_STYLUS, BTN_STYLUS2,
					BTN_STYLUS3 };
	/*
	 * Exactly left/right/middle: the kernel then treats the device as an
	 * absolute mouse rather than also creating a joystick node for it.
	 */
	static const int mouse_keys[] = { BTN_LEFT, BTN_RIGHT, BTN_MIDDLE };
	const int *keys = mouse ? mouse_keys : pen_keys;
	size_t nkeys = mouse ? sizeof(mouse_keys) / sizeof(mouse_keys[0])
			     : sizeof(pen_keys) / sizeof(pen_keys[0]);

	int err = ioctl(fd, UI_SET_EVBIT, EV_KEY) | ioctl(fd, UI_SET_EVBIT, EV_ABS);
	if (!mouse)
		err |= ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_POINTER);
	for (size_t i = 0; i < nkeys; i++)
		err |= ioctl(fd, UI_SET_KEYBIT, keys[i]);
	err |= ioctl(fd, UI_SET_ABSBIT, ABS_X) | ioctl(fd, UI_SET_ABSBIT, ABS_Y);
	err |= abs_setup(fd, ABS_X, 0, PEN_AXIS_MAX, xres < 1 ? 1 : xres);
	err |= abs_setup(fd, ABS_Y, 0, PEN_AXIS_MAX, yres < 1 ? 1 : yres);
	if (!mouse) {
		err |= ioctl(fd, UI_SET_ABSBIT, ABS_PRESSURE) | ioctl(fd, UI_SET_ABSBIT, ABS_TILT_X) |
		       ioctl(fd, UI_SET_ABSBIT, ABS_TILT_Y);
		err |= abs_setup(fd, ABS_PRESSURE, 0, PEN_PRESSURE_MAX, 0);
		/* Tilt is reported in degrees; resolution is in units per radian. */
		err |= abs_setup(fd, ABS_TILT_X, -90, 90, 57);
		err |= abs_setup(fd, ABS_TILT_Y, -90, 90, 57);
	}
	if (err || dev_setup(fd, name, version) < 0) {
		int saved = errno;
		close(fd);
		errno = saved;
		return -1;
	}
	log_debug("virtual %s '%s': %.0f x %.0f mm active, resolution %d x %d units/mm",
		  mouse ? "absolute mouse" : "pen", name, w_mm, h_mm, xres, yres);
	return fd;
}

static bool needs_keys_device(const struct config *cfg, bool *mouse)
{
	bool any = false;
	*mouse = false;
	for (int i = 0; i < T501_NUM_KEYS + 2; i++) {
		const struct action *a = i < T501_NUM_KEYS ? &cfg->key[i]
				       : i == T501_NUM_KEYS ? &cfg->pen_lower : &cfg->pen_upper;
		if (a->type == ACT_KEYS)
			any = true;
		else if (a->type == ACT_MOUSE || a->type == ACT_SCROLL)
			any = *mouse = true;
	}
	return any;
}

static int create_keys(const struct config *cfg, const char *name, uint16_t version)
{
	bool mouse;
	if (!needs_keys_device(cfg, &mouse))
		return -2;

	int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return -1;

	size_t n;
	const int *codes = config_known_keycodes(&n);
	int err = ioctl(fd, UI_SET_EVBIT, EV_KEY);
	for (size_t i = 0; i < n; i++)
		err |= ioctl(fd, UI_SET_KEYBIT, codes[i]);
	/*
	 * Only become a pointer when an action needs it: desktops may treat any
	 * new mouse as "external mouse connected" (e.g. to disable a touchpad).
	 */
	if (mouse) {
		err |= ioctl(fd, UI_SET_EVBIT, EV_REL);
		err |= ioctl(fd, UI_SET_KEYBIT, BTN_LEFT) | ioctl(fd, UI_SET_KEYBIT, BTN_RIGHT) |
		       ioctl(fd, UI_SET_KEYBIT, BTN_MIDDLE);
		err |= ioctl(fd, UI_SET_RELBIT, REL_X) | ioctl(fd, UI_SET_RELBIT, REL_Y) |
		       ioctl(fd, UI_SET_RELBIT, REL_WHEEL) | ioctl(fd, UI_SET_RELBIT, REL_WHEEL_HI_RES);
	}
	if (err || dev_setup(fd, name, version) < 0) {
		int saved = errno;
		close(fd);
		errno = saved;
		return -1;
	}
	return fd;
}

int vdev_create(struct vdev *v, const struct config *cfg, const char *product, uint16_t version)
{
	char name[UINPUT_MAX_NAME_SIZE];

	memset(v, 0, sizeof(*v));
	v->cfg = cfg;
	v->keys_fd = -1;

	snprintf(name, sizeof(name), "%s Pen", product);
	v->pen_fd = create_pen(cfg, name, version);
	if (v->pen_fd < 0)
		return -1;

	snprintf(name, sizeof(name), "%s Keys", product);
	v->keys_fd = create_keys(cfg, name, version);
	if (v->keys_fd == -1) {
		int saved = errno;
		vdev_destroy(v);
		errno = saved;
		return -1;
	}
	if (v->keys_fd < 0)
		v->keys_fd = -1;
	return 0;
}

/* Runs an action's press or release on the right device. */
static void run_action(struct vdev *v, const struct action *a, bool press, struct frame *pen,
		       struct frame *keys)
{
	switch (a->type) {
	case ACT_NONE:
		break;
	case ACT_STYLUS:
		put_pen(v, pen, EV_KEY, a->code[0], press);
		break;
	case ACT_MOUSE:
		put(keys, EV_KEY, a->code[0], press);
		break;
	case ACT_SCROLL:
		if (press) {
			put(keys, EV_REL, REL_WHEEL, a->code[0]);
			put(keys, EV_REL, REL_WHEEL_HI_RES, a->code[0] * 120);
		}
		break;
	case ACT_KEYS:
		if (press) {
			for (int i = 0; i < a->n; i++)
				put(keys, EV_KEY, a->code[i], 1);
		} else {
			for (int i = a->n - 1; i >= 0; i--)
				put(keys, EV_KEY, a->code[i], 0);
		}
		/* Separate frames so apps see modifiers before the key. */
		flush(v->keys_fd, keys);
		break;
	}
}

static void update_keys(struct vdev *v, uint16_t keys_now, struct frame *pen, struct frame *keys)
{
	uint16_t changed = keys_now ^ v->keys_sent;

	for (int i = 0; i < T501_NUM_KEYS && changed; i++) {
		uint16_t bit = (uint16_t)(1u << T501_KEY_BIT[i]);
		if (changed & bit)
			run_action(v, &v->cfg->key[i], keys_now & bit, pen, keys);
	}
	v->keys_sent = keys_now;
}

void vdev_update(struct vdev *v, const struct pen_output *p, uint16_t keys_now)
{
	struct frame pen = { .n = 0 }, keys = { .n = 0 };
	struct pen_output *s = &v->sent;

	update_keys(v, keys_now, &pen, &keys);
	flush(v->keys_fd, &keys);

	if (!p->in_prox) {
		if (!s->in_prox) {
			flush(v->pen_fd, &pen);
			return;
		}
		/* Release tip and buttons first, then leave proximity. */
		if (s->touch)
			put_pen(v, &pen, EV_KEY, BTN_TOUCH, 0);
		put_pen(v, &pen, EV_ABS, ABS_PRESSURE, 0);
		if (s->button_lower)
			run_action(v, &v->cfg->pen_lower, false, &pen, &keys);
		if (s->button_upper)
			run_action(v, &v->cfg->pen_upper, false, &pen, &keys);
		flush(v->keys_fd, &keys);
		flush(v->pen_fd, &pen);
		put_pen(v, &pen, EV_KEY, BTN_TOOL_PEN, 0);
		flush(v->pen_fd, &pen);
		memset(s, 0, sizeof(*s));
		return;
	}

	if (!s->in_prox) {
		/*
		 * Enter proximity with zero pressure: libinput takes the pressure
		 * seen at proximity-in as the pen's resting offset.
		 */
		put_pen(v, &pen, EV_KEY, BTN_TOOL_PEN, 1);
		put_pen(v, &pen, EV_ABS, ABS_X, p->x);
		put_pen(v, &pen, EV_ABS, ABS_Y, p->y);
		put_pen(v, &pen, EV_ABS, ABS_PRESSURE, 0);
		put_pen(v, &pen, EV_ABS, ABS_TILT_X, p->tilt_x);
		put_pen(v, &pen, EV_ABS, ABS_TILT_Y, p->tilt_y);
		flush(v->pen_fd, &pen);
		s->in_prox = true;
		s->x = p->x;
		s->y = p->y;
		s->tilt_x = p->tilt_x;
		s->tilt_y = p->tilt_y;
	}

	if (p->x != s->x)
		put_pen(v, &pen, EV_ABS, ABS_X, p->x);
	if (p->y != s->y)
		put_pen(v, &pen, EV_ABS, ABS_Y, p->y);
	if (p->tilt_x != s->tilt_x)
		put_pen(v, &pen, EV_ABS, ABS_TILT_X, p->tilt_x);
	if (p->tilt_y != s->tilt_y)
		put_pen(v, &pen, EV_ABS, ABS_TILT_Y, p->tilt_y);
	if (p->pressure != s->pressure)
		put_pen(v, &pen, EV_ABS, ABS_PRESSURE, p->pressure);
	if (p->touch != s->touch)
		put_pen(v, &pen, EV_KEY, BTN_TOUCH, p->touch);
	if (p->button_lower != s->button_lower)
		run_action(v, &v->cfg->pen_lower, p->button_lower, &pen, &keys);
	if (p->button_upper != s->button_upper)
		run_action(v, &v->cfg->pen_upper, p->button_upper, &pen, &keys);
	flush(v->pen_fd, &pen);
	flush(v->keys_fd, &keys);
	*s = *p;
}

void vdev_release_all(struct vdev *v)
{
	struct pen_output none = { 0 };
	vdev_update(v, &none, 0);
}

void vdev_destroy(struct vdev *v)
{
	if (v->pen_fd >= 0) {
		ioctl(v->pen_fd, UI_DEV_DESTROY);
		close(v->pen_fd);
	}
	if (v->keys_fd >= 0) {
		ioctl(v->keys_fd, UI_DEV_DESTROY);
		close(v->keys_fd);
	}
	v->pen_fd = v->keys_fd = -1;
}

#include "config.h"

#include <ctype.h>
#include <errno.h>
#include <linux/input-event-codes.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "log.h"

struct name_code {
	const char *name;
	int code;
};

/* Key names accepted in combos. The first name listed for a code is canonical. */
static const struct name_code key_names[] = {
	{ "a", KEY_A }, { "b", KEY_B }, { "c", KEY_C }, { "d", KEY_D },
	{ "e", KEY_E }, { "f", KEY_F }, { "g", KEY_G }, { "h", KEY_H },
	{ "i", KEY_I }, { "j", KEY_J }, { "k", KEY_K }, { "l", KEY_L },
	{ "m", KEY_M }, { "n", KEY_N }, { "o", KEY_O }, { "p", KEY_P },
	{ "q", KEY_Q }, { "r", KEY_R }, { "s", KEY_S }, { "t", KEY_T },
	{ "u", KEY_U }, { "v", KEY_V }, { "w", KEY_W }, { "x", KEY_X },
	{ "y", KEY_Y }, { "z", KEY_Z },
	{ "1", KEY_1 }, { "2", KEY_2 }, { "3", KEY_3 }, { "4", KEY_4 },
	{ "5", KEY_5 }, { "6", KEY_6 }, { "7", KEY_7 }, { "8", KEY_8 },
	{ "9", KEY_9 }, { "0", KEY_0 },
	{ "f1", KEY_F1 }, { "f2", KEY_F2 }, { "f3", KEY_F3 }, { "f4", KEY_F4 },
	{ "f5", KEY_F5 }, { "f6", KEY_F6 }, { "f7", KEY_F7 }, { "f8", KEY_F8 },
	{ "f9", KEY_F9 }, { "f10", KEY_F10 }, { "f11", KEY_F11 }, { "f12", KEY_F12 },
	{ "ctrl", KEY_LEFTCTRL }, { "control", KEY_LEFTCTRL }, { "lctrl", KEY_LEFTCTRL },
	{ "rctrl", KEY_RIGHTCTRL },
	{ "shift", KEY_LEFTSHIFT }, { "lshift", KEY_LEFTSHIFT }, { "rshift", KEY_RIGHTSHIFT },
	{ "alt", KEY_LEFTALT }, { "lalt", KEY_LEFTALT },
	{ "altgr", KEY_RIGHTALT }, { "ralt", KEY_RIGHTALT },
	{ "super", KEY_LEFTMETA }, { "meta", KEY_LEFTMETA }, { "win", KEY_LEFTMETA },
	{ "space", KEY_SPACE }, { "tab", KEY_TAB }, { "enter", KEY_ENTER },
	{ "return", KEY_ENTER }, { "esc", KEY_ESC }, { "escape", KEY_ESC },
	{ "backspace", KEY_BACKSPACE }, { "delete", KEY_DELETE }, { "insert", KEY_INSERT },
	{ "home", KEY_HOME }, { "end", KEY_END },
	{ "pageup", KEY_PAGEUP }, { "pagedown", KEY_PAGEDOWN },
	{ "up", KEY_UP }, { "down", KEY_DOWN }, { "left", KEY_LEFT }, { "right", KEY_RIGHT },
	{ "minus", KEY_MINUS }, { "-", KEY_MINUS },
	{ "equal", KEY_EQUAL }, { "=", KEY_EQUAL },
	{ "bracketleft", KEY_LEFTBRACE }, { "[", KEY_LEFTBRACE },
	{ "bracketright", KEY_RIGHTBRACE }, { "]", KEY_RIGHTBRACE },
	{ "semicolon", KEY_SEMICOLON }, { ";", KEY_SEMICOLON },
	{ "apostrophe", KEY_APOSTROPHE }, { "'", KEY_APOSTROPHE },
	{ "grave", KEY_GRAVE }, { "`", KEY_GRAVE },
	{ "backslash", KEY_BACKSLASH }, { "\\", KEY_BACKSLASH },
	{ "comma", KEY_COMMA }, { ",", KEY_COMMA },
	{ "period", KEY_DOT }, { "dot", KEY_DOT }, { ".", KEY_DOT },
	{ "slash", KEY_SLASH }, { "/", KEY_SLASH },
	{ "kpplus", KEY_KPPLUS }, { "kpminus", KEY_KPMINUS },
	{ "kpasterisk", KEY_KPASTERISK }, { "kpslash", KEY_KPSLASH },
	{ "kpenter", KEY_KPENTER },
	{ "capslock", KEY_CAPSLOCK }, { "print", KEY_SYSRQ }, { "menu", KEY_COMPOSE },
};

static const struct name_code special_names[] = {
	{ "mouse-left", BTN_LEFT }, { "mouse-right", BTN_RIGHT }, { "mouse-middle", BTN_MIDDLE },
	{ "stylus", BTN_STYLUS }, { "stylus2", BTN_STYLUS2 }, { "stylus3", BTN_STYLUS3 },
};

static int lookup_key(const char *name)
{
	for (size_t i = 0; i < sizeof(key_names) / sizeof(key_names[0]); i++)
		if (strcasecmp(key_names[i].name, name) == 0)
			return key_names[i].code;
	return -1;
}

static const char *key_name(int code)
{
	for (size_t i = 0; i < sizeof(key_names) / sizeof(key_names[0]); i++)
		if (key_names[i].code == code)
			return key_names[i].name;
	for (size_t i = 0; i < sizeof(special_names) / sizeof(special_names[0]); i++)
		if (special_names[i].code == code)
			return special_names[i].name;
	return "?";
}

const int *config_known_keycodes(size_t *n)
{
	static int codes[sizeof(key_names) / sizeof(key_names[0])];
	static size_t count;

	if (count == 0) {
		for (size_t i = 0; i < sizeof(key_names) / sizeof(key_names[0]); i++) {
			bool dup = false;
			for (size_t j = 0; j < count; j++)
				dup = dup || codes[j] == key_names[i].code;
			if (!dup)
				codes[count++] = key_names[i].code;
		}
	}
	*n = count;
	return codes;
}

static char *trim(char *s)
{
	while (isspace((unsigned char)*s))
		s++;
	char *e = s + strlen(s);
	while (e > s && isspace((unsigned char)e[-1]))
		*--e = '\0';
	return s;
}

int action_parse(const char *s, struct action *a, char *err, size_t errlen)
{
	char buf[256];

	memset(a, 0, sizeof(*a));
	snprintf(buf, sizeof(buf), "%s", s);
	char *v = trim(buf);

	if (*v == '\0' || strcasecmp(v, "none") == 0 || strcasecmp(v, "disabled") == 0)
		return 0;
	if (strcasecmp(v, "scroll-up") == 0 || strcasecmp(v, "scroll-down") == 0) {
		a->type = ACT_SCROLL;
		a->n = 1;
		a->code[0] = strcasecmp(v, "scroll-up") == 0 ? 1 : -1;
		return 0;
	}
	for (size_t i = 0; i < sizeof(special_names) / sizeof(special_names[0]); i++) {
		if (strcasecmp(v, special_names[i].name) == 0) {
			a->type = strncmp(v, "mouse", 5) == 0 ? ACT_MOUSE : ACT_STYLUS;
			a->n = 1;
			a->code[0] = special_names[i].code;
			return 0;
		}
	}

	a->type = ACT_KEYS;
	for (char *tok = v; tok;) {
		char *next = strchr(tok, '+');
		if (next)
			*next++ = '\0';
		tok = trim(tok);
		if (*tok == '\0') {
			snprintf(err, errlen, "empty key in combo (for '+' use kpplus or equal)");
			return -1;
		}
		int code = lookup_key(tok);
		if (code < 0) {
			snprintf(err, errlen, "unknown key '%s'", tok);
			return -1;
		}
		if (a->n == ACTION_MAX_CODES) {
			snprintf(err, errlen, "too many keys in combo (max %d)", ACTION_MAX_CODES);
			return -1;
		}
		a->code[a->n++] = code;
		tok = next;
	}
	return 0;
}

void action_format(const struct action *a, char *buf, size_t len)
{
	switch (a->type) {
	case ACT_NONE:
		snprintf(buf, len, "none");
		return;
	case ACT_SCROLL:
		snprintf(buf, len, "%s", a->code[0] > 0 ? "scroll-up" : "scroll-down");
		return;
	case ACT_MOUSE:
	case ACT_STYLUS:
		snprintf(buf, len, "%s", key_name(a->code[0]));
		return;
	case ACT_KEYS:
		buf[0] = '\0';
		for (int i = 0; i < a->n; i++) {
			size_t used = strlen(buf);
			snprintf(buf + used, len - used, "%s%s", i ? "+" : "", key_name(a->code[i]));
		}
		return;
	}
}

static void set_action(struct action *a, const char *s)
{
	char err[64];
	if (action_parse(s, a, err, sizeof(err)) != 0)
		abort(); /* only used for built-in defaults */
}

void config_defaults(struct config *c)
{
	/* Vendor defaults for the T501 (from its macOS driver), with Cmd -> Ctrl. */
	static const char *const keys[T501_NUM_KEYS] = {
		"e", "b", "ctrl+minus", "ctrl+equal", "bracketleft", "bracketright",
		"scroll-up", "tab", "scroll-down", "space", "ctrl", "alt",
	};

	memset(c, 0, sizeof(*c));
	c->mode = MODE_MOUSE;
	for (int i = 0; i < T501_NUM_KEYS; i++)
		set_action(&c->key[i], keys[i]);
	set_action(&c->pen_lower, "stylus");
	set_action(&c->pen_upper, "stylus2");

	c->tracker = (struct tracker_config){
		.area = { 0, 0, T501_AXIS_MAX, T501_AXIS_MAX },
		.pressure_rest = 1620,
		.pressure_full = 740,
		.click_force = 130,
		.pressure_gamma = 1.0,
		.prox_timeout_ms = 100,
	};
	c->tip_percent = 6; /* just above libinput's 5% tip-down threshold */
	c->click_slop_mm = -1; /* auto: depends on mode */
	c->width_mm = 254.0; /* 10 x 6 in */
	c->height_mm = 152.4;
}

void config_default_path(char *buf, size_t len)
{
	const char *xdg = getenv("XDG_CONFIG_HOME");
	const char *home = getenv("HOME");

	if (xdg && *xdg)
		snprintf(buf, len, "%s/bosto-driver/config", xdg);
	else
		snprintf(buf, len, "%s/.config/bosto-driver/config", home ? home : "");
}

static bool parse_ints(const char *v, int *out, int n)
{
	char *end;
	for (int i = 0; i < n; i++) {
		errno = 0;
		long x = strtol(v, &end, 10);
		if (end == v || errno)
			return false;
		out[i] = (int)x;
		v = end;
	}
	while (isspace((unsigned char)*v))
		v++;
	return *v == '\0';
}

static bool parse_doubles(const char *v, double *out, int n)
{
	char *end;
	for (int i = 0; i < n; i++) {
		errno = 0;
		out[i] = strtod(v, &end);
		if (end == v || errno)
			return false;
		v = end;
	}
	while (isspace((unsigned char)*v))
		v++;
	return *v == '\0';
}

bool config_set(struct config *c, const char *k, const char *v, char *err, size_t errlen)
{
	struct tracker_config *t = &c->tracker;
	int iv[4];
	double dv[2];

	if (strcmp(k, "mode") == 0) {
		if (strcasecmp(v, "tablet") == 0) {
			c->mode = MODE_TABLET;
		} else if (strcasecmp(v, "mouse") == 0) {
			c->mode = MODE_MOUSE;
		} else {
			snprintf(err, errlen, "expected 'tablet' or 'mouse'");
			return false;
		}
		return true;
	}
	if (strcmp(k, "click_slop_mm") == 0) {
		if (!parse_doubles(v, dv, 1) || dv[0] < 0 || dv[0] > 10) {
			snprintf(err, errlen, "expected mm, 0..10 (0 disables)");
			return false;
		}
		c->click_slop_mm = dv[0];
		return true;
	}
	if (strcmp(k, "click_force") == 0) {
		if (!parse_ints(v, iv, 1) || iv[0] < 20 || iv[0] > 600) {
			snprintf(err, errlen, "expected raw units 20..600");
			return false;
		}
		t->click_force = iv[0];
		return true;
	}

	if (strncmp(k, "key", 3) == 0 && isdigit((unsigned char)k[3])) {
		char *end;
		long idx = strtol(k + 3, &end, 10);
		if (*end != '\0' || idx < 1 || idx > T501_NUM_KEYS) {
			snprintf(err, errlen, "express keys are key1..key%d", T501_NUM_KEYS);
			return false;
		}
		struct action a;
		if (action_parse(v, &a, err, errlen) != 0)
			return false;
		if (a.type == ACT_STYLUS) {
			snprintf(err, errlen, "stylus buttons can only be assigned to pen buttons");
			return false;
		}
		c->key[idx - 1] = a;
		return true;
	}
	if (strcmp(k, "pen_lower") == 0 || strcmp(k, "pen_upper") == 0) {
		struct action *a = k[4] == 'l' ? &c->pen_lower : &c->pen_upper;
		return action_parse(v, a, err, errlen) == 0;
	}
	if (strcmp(k, "area") == 0) {
		if (!parse_ints(v, iv, 4) || iv[0] < 0 || iv[1] < 0 || iv[2] > T501_AXIS_MAX ||
		    iv[3] > T501_AXIS_MAX || iv[2] - iv[0] < 100 || iv[3] - iv[1] < 100) {
			snprintf(err, errlen, "expected 'x0 y0 x1 y1' within 0..%d", T501_AXIS_MAX);
			return false;
		}
		memcpy(t->area, iv, sizeof(iv));
		c->area_set = true;
		return true;
	}
	if (strcmp(k, "aspect") == 0) {
		double w, h;
		if (strcasecmp(v, "none") == 0 || strcmp(v, "0") == 0) {
			c->aspect = 0;
			return true;
		}
		if (sscanf(v, "%lf:%lf", &w, &h) != 2 || w <= 0 || h <= 0) {
			snprintf(err, errlen, "expected W:H, e.g. 16:9, or none");
			return false;
		}
		c->aspect = w / h;
		return true;
	}
	if (strcmp(k, "size_mm") == 0) {
		if (!parse_doubles(v, dv, 2) || dv[0] <= 0 || dv[1] <= 0) {
			snprintf(err, errlen, "expected 'width height' in mm");
			return false;
		}
		c->width_mm = dv[0];
		c->height_mm = dv[1];
		return true;
	}
	if (strcmp(k, "pressure_full") == 0 || strcmp(k, "pressure_rest") == 0 ||
	    strcmp(k, "tip_pressure") == 0 || strcmp(k, "prox_timeout_ms") == 0) {
		if (!parse_ints(v, iv, 1) || iv[0] < 0) {
			snprintf(err, errlen, "expected a non-negative integer");
			return false;
		}
		if (strcmp(k, "pressure_full") == 0)
			t->pressure_full = iv[0];
		else if (strcmp(k, "pressure_rest") == 0)
			t->pressure_rest = iv[0];
		else if (strcmp(k, "prox_timeout_ms") == 0)
			t->prox_timeout_ms = iv[0] < 20 ? 20 : iv[0];
		else if (iv[0] > 50) {
			snprintf(err, errlen, "tip_pressure is a percentage, 0..50");
			return false;
		} else
			c->tip_percent = iv[0];
		return true;
	}
	if (strcmp(k, "pressure_gamma") == 0) {
		if (!parse_doubles(v, dv, 1) || dv[0] < 0.1 || dv[0] > 10) {
			snprintf(err, errlen, "expected a number between 0.1 and 10");
			return false;
		}
		t->pressure_gamma = dv[0];
		return true;
	}
	snprintf(err, errlen, "unknown setting '%s'", k);
	return false;
}

int config_load(struct config *c, const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) {
		log_error("cannot read config %s: %s", path, strerror(errno));
		return -1;
	}

	char line[512];
	int lineno = 0, errors = 0;
	while (fgets(line, sizeof(line), f)) {
		lineno++;
		char *hash = strchr(line, '#');
		if (hash)
			*hash = '\0';
		char *s = trim(line);
		if (*s == '\0')
			continue;
		char *eq = strchr(s, '=');
		if (!eq) {
			log_error("%s:%d: expected 'name = value'", path, lineno);
			errors++;
			continue;
		}
		*eq = '\0';
		char *k = trim(s), *v = trim(eq + 1), err[128];
		if (!config_set(c, k, v, err, sizeof(err))) {
			log_error("%s:%d: %s: %s", path, lineno, k, err);
			errors++;
		}
	}
	fclose(f);
	return errors ? -1 : 0;
}

void config_finalize(struct config *c)
{
	c->tracker.tip_pressure = (PEN_PRESSURE_MAX * c->tip_percent + 50) / 100;
	if (c->click_slop_mm < 0) /* taps slide up to ~1.2 mm; drawing wants none */
		c->click_slop_mm = c->mode == MODE_MOUSE ? 1.5 : 0;
	c->tracker.click_slop_mm = c->click_slop_mm;
	c->tracker.mm_per_unit_x = c->width_mm / T501_AXIS_MAX;
	c->tracker.mm_per_unit_y = c->height_mm / T501_AXIS_MAX;

	if (c->aspect <= 0)
		return;
	if (c->area_set) {
		log_info("'area' is set, ignoring 'aspect'");
		return;
	}

	/* Largest centred region of the surface with the requested aspect ratio. */
	double w = c->width_mm, h = c->height_mm;
	int *a = c->tracker.area;
	if (w / h > c->aspect) {
		double keep = h * c->aspect / w;
		int margin = (int)((1.0 - keep) * T501_AXIS_MAX / 2);
		a[0] = margin;
		a[2] = T501_AXIS_MAX - margin;
	} else {
		double keep = w / c->aspect / h;
		int margin = (int)((1.0 - keep) * T501_AXIS_MAX / 2);
		a[1] = margin;
		a[3] = T501_AXIS_MAX - margin;
	}
}

void config_active_size_mm(const struct config *c, double *w, double *h)
{
	const int *a = c->tracker.area;
	*w = c->width_mm * (a[2] - a[0]) / T501_AXIS_MAX;
	*h = c->height_mm * (a[3] - a[1]) / T501_AXIS_MAX;
}

void config_print(const struct config *c, FILE *f)
{
	const struct tracker_config *t = &c->tracker;
	char buf[128];

	fprintf(f, "# bosto-driver configuration\n"
		   "\n"
		   "# tablet: a real pen with pressure and tilt. On GNOME (Wayland) the\n"
		   "#   cursor can be invisible while hovering over app windows.\n"
		   "# mouse: an absolute mouse with a normal cursor everywhere, but no\n"
		   "#   pressure or tilt.\n"
		   "mode = %s\n"
		   "\n",
		c->mode == MODE_MOUSE ? "mouse" : "tablet");
	fprintf(f, "# Express keys are numbered in physical order: top to bottom, then the\n"
		   "# next column. An action is a key combo joined with '+' (ctrl+shift+z,\n"
		   "# alt+f4, bracketleft, kpplus, ...), mouse-left / mouse-right /\n"
		   "# mouse-middle, scroll-up / scroll-down, or none.\n");
	for (int i = 0; i < T501_NUM_KEYS; i++) {
		action_format(&c->key[i], buf, sizeof(buf));
		fprintf(f, "key%d = %s\n", i + 1, buf);
	}
	fprintf(f, "\n# Pen side buttons. stylus / stylus2 / stylus3 are native pen buttons\n"
		   "# (the desktop decides what they do; GNOME: stylus = right click); in\n"
		   "# mouse mode they become right / middle / middle. Any express-key\n"
		   "# action also works here.\n");
	action_format(&c->pen_lower, buf, sizeof(buf));
	fprintf(f, "pen_lower = %s\n", buf);
	action_format(&c->pen_upper, buf, sizeof(buf));
	fprintf(f, "pen_upper = %s\n", buf);

	fprintf(f, "\n# Physical size of the whole drawing surface, in mm (sets the\n"
		   "# resolution the desktop sees, which matters for keeping aspect ratio).\n"
		   "size_mm = %g %g\n", c->width_mm, c->height_mm);
	fprintf(f, "\n# Restrict the active region: raw 'x0 y0 x1 y1' in 0..%d (the default\n"
		   "# is the whole surface), or crop it centred to a screen aspect ratio\n"
		   "# such as 16:9 so circles stay round. 'area' wins if both are set.\n"
		   "area = %d %d %d %d\n"
		   "aspect = ",
		T501_AXIS_MAX, t->area[0], t->area[1], t->area[2], t->area[3]);
	if (c->aspect > 0)
		fprintf(f, "%g:1\n", c->aspect);
	else
		fprintf(f, "none\n");
	fprintf(f, "\n# Pressure: raw readings are ~1600-1650 with no force and ~%d at full\n"
		   "# force. tip_pressure is the %% of the range sent at first contact;\n"
		   "# gamma > 1 makes light strokes lighter.\n"
		   "pressure_full = %d\n"
		   "pressure_rest = %d\n"
		   "tip_pressure = %d\n"
		   "pressure_gamma = %g\n",
		t->pressure_full, t->pressure_full, t->pressure_rest,
		c->tip_percent, t->pressure_gamma);
	fprintf(f, "\n# Force (raw units; ~%d = full force) that makes a click. Half of it\n"
		   "# releases. Hovering a millimetre above the surface already reads up\n"
		   "# to ~60, so values much below 120 cause clicks without touching;\n"
		   "# raise it if clicks still feel too eager, lower it for lighter taps.\n"
		   "click_force = %d\n",
		t->pressure_rest - t->pressure_full, t->click_force);
	fprintf(f, "\n# While pressing, keep the pointer at the press point until the pen has\n"
		   "# moved this far (mm), so taps are clean clicks instead of tiny drags.\n"
		   "# Default 1.5 in mouse mode, 0 in tablet mode.\n"
		   "click_slop_mm = %g\n",
		c->click_slop_mm < 0 ? (c->mode == MODE_MOUSE ? 1.5 : 0) : c->click_slop_mm);
	fprintf(f, "\n# Silence (ms) after which a quickly lifted pen counts as gone.\n"
		   "prox_timeout_ms = %d\n", t->prox_timeout_ms);
}

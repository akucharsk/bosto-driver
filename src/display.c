#include "display.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* Pixels; far beyond any real desktop, and keeps the arithmetic small. */
#define DESK_MAX 100000

static bool parse_size(const char *s, int *w, int *h)
{
	int n = -1;
	return sscanf(s, "%dx%d%n", w, h, &n) == 2 && n == (int)strlen(s);
}

static bool parse_geometry(const char *s, int *w, int *h, int *x, int *y)
{
	int n = -1;
	return sscanf(s, "%dx%d+%d+%d%n", w, h, x, y, &n) == 4 && n == (int)strlen(s);
}

bool display_parse(const char *s, struct display_target *t, const char **err)
{
	struct display_target r = { 0 };
	char name[DISPLAY_NAME_MAX + 1], geom[64], desk[64], extra[2];
	const char *ignored;

	if (!err)
		err = &ignored;
	int k = sscanf(s, "%64s %63s %63s %1s", name, geom, desk, extra);
	if (k < 1) {
		*err = "no display given";
		return false;
	}
	if (k == 2) {
		*err = "expected the display's WxH+X+Y and the desktop's WxH";
		return false;
	}
	if (k > 3) {
		*err = "unexpected text after the desktop size";
		return false;
	}
	if (strlen(name) >= DISPLAY_NAME_MAX) {
		*err = "display name too long";
		return false;
	}
	if (strcmp(name, "all") == 0) {
		if (k != 1) {
			*err = "'all' takes no geometry";
			return false;
		}
		*t = r;
		return true;
	}
	strcpy(r.name, name);
	if (k == 1) { /* chosen, but not connected right now */
		*t = r;
		return true;
	}

	if (!parse_geometry(geom, &r.w, &r.h, &r.x, &r.y)) {
		*err = "display geometry must look like 1920x1080+0+0";
		return false;
	}
	if (!parse_size(desk, &r.desk_w, &r.desk_h)) {
		*err = "desktop size must look like 3840x1080";
		return false;
	}
	if (r.desk_w <= 0 || r.desk_h <= 0 || r.desk_w > DESK_MAX || r.desk_h > DESK_MAX ||
	    r.w <= 0 || r.h <= 0 || r.x < 0 || r.y < 0 || r.w > r.desk_w || r.h > r.desk_h ||
	    r.x > r.desk_w - r.w || r.y > r.desk_h - r.h) {
		*err = "the display does not fit inside the desktop";
		return false;
	}
	r.placed = true;
	*t = r;
	return true;
}

void display_format(const struct display_target *t, char *buf, size_t len)
{
	if (!t->name[0])
		snprintf(buf, len, "all");
	else if (!t->placed)
		snprintf(buf, len, "%s", t->name);
	else
		snprintf(buf, len, "%s %dx%d+%d+%d %dx%d", t->name, t->w, t->h, t->x, t->y, t->desk_w,
			 t->desk_h);
}

bool display_equal(const struct display_target *a, const struct display_target *b)
{
	char ta[DISPLAY_TEXT_MAX], tb[DISPLAY_TEXT_MAX];

	display_format(a, ta, sizeof(ta));
	display_format(b, tb, sizeof(tb));
	return strcmp(ta, tb) == 0;
}

/* ceil(px * range / size): the first axis value that lands at or past pixel px. */
static int axis_edge(long long px, long long size, long long range)
{
	return (int)((px * range + size - 1) / size);
}

void display_output_range(const struct display_target *t, int axis_max, int out[4])
{
	out[0] = out[1] = 0;
	out[2] = out[3] = axis_max;
	if (!t->placed || t->desk_w <= 0 || t->desk_h <= 0)
		return;

	/*
	 * libinput turns axis value v into desktop position v * size / range,
	 * so [lo, hi] starts at the display's first pixel and ends before the
	 * next display's first one: the pointer cannot spill onto a neighbour.
	 */
	long long range = (long long)axis_max + 1;
	out[0] = axis_edge(t->x, t->desk_w, range);
	out[1] = axis_edge(t->y, t->desk_h, range);
	out[2] = axis_edge((long long)t->x + t->w, t->desk_w, range) - 1;
	out[3] = axis_edge((long long)t->y + t->h, t->desk_h, range) - 1;
	for (int i = 0; i < 2; i++)
		if (out[i + 2] < out[i])
			out[i + 2] = out[i];
}

bool display_request(struct display_target *cur, const char *req, char *reply, size_t len)
{
	char text[DISPLAY_TEXT_MAX];
	bool changed = false;

	if (strncmp(req, "set ", 4) == 0) {
		struct display_target t;
		const char *err;
		if (!display_parse(req + 4, &t, &err)) {
			snprintf(reply, len, "error %s", err);
			return false;
		}
		changed = !display_equal(cur, &t);
		*cur = t;
	} else if (strcmp(req, "get") != 0) {
		snprintf(reply, len, "error unknown request (expected 'get' or 'set <display>')");
		return false;
	}
	display_format(cur, text, sizeof(text));
	snprintf(reply, len, "ok %s", text);
	return changed;
}

void display_state_path(char *buf, size_t len)
{
	const char *xdg = getenv("XDG_STATE_HOME");
	const char *home = getenv("HOME");

	if (xdg && *xdg)
		snprintf(buf, len, "%s/bosto-driver/display", xdg);
	else
		snprintf(buf, len, "%s/.local/state/bosto-driver/display", home ? home : "");
}

int display_load(const char *path, struct display_target *t, const char **err)
{
	FILE *f = fopen(path, "r");
	char line[256];

	if (!f) {
		if (errno == ENOENT)
			return 0;
		*err = strerror(errno);
		return -1;
	}
	int result = 0;
	while (fgets(line, sizeof(line), f)) {
		char *s = line;
		while (isspace((unsigned char)*s))
			s++;
		if (*s == '\0' || *s == '#')
			continue;
		result = display_parse(s, t, err) ? 1 : -1;
		break;
	}
	fclose(f);
	return result;
}

/* Creates every missing directory leading up to the file at path. */
static int make_parents(const char *path)
{
	char dir[4096];

	if (snprintf(dir, sizeof(dir), "%s", path) >= (int)sizeof(dir)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	for (char *p = dir + 1; *p; p++) {
		if (*p != '/')
			continue;
		*p = '\0';
		if (mkdir(dir, 0700) < 0 && errno != EEXIST)
			return -1;
		*p = '/';
	}
	return 0;
}

int display_save(const char *path, const struct display_target *t)
{
	char tmp[4096], text[DISPLAY_TEXT_MAX];

	if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	if (make_parents(path) < 0)
		return -1;
	FILE *f = fopen(tmp, "w");
	if (!f)
		return -1;
	display_format(t, text, sizeof(text));
	fprintf(f, "# Display the Bosto tablet's pen covers; set it with bosto-display.\n%s\n", text);
	if (fclose(f) != 0 || rename(tmp, path) < 0) {
		int saved = errno;
		remove(tmp);
		errno = saved;
		return -1;
	}
	return 0;
}

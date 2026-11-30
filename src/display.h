/*
 * Which display the pen covers. The desktop stretches the virtual device's
 * absolute axes over the bounding box of all displays, so to keep the pen on
 * one display the driver only emits coordinates inside that display's share
 * of the axis range. The driver does not know the monitor layout itself:
 * bosto-display tells it where the chosen display is.
 */
#ifndef BOSTO_DISPLAY_H
#define BOSTO_DISPLAY_H

#include <stdbool.h>
#include <stddef.h>

#define DISPLAY_NAME_MAX 64
#define DISPLAY_TEXT_MAX 128 /* room for display_format()'s longest result */

struct display_target {
	char name[DISPLAY_NAME_MAX]; /* connector, e.g. "DP-2"; "" = all displays */
	bool placed;                 /* the geometry below is known (display connected) */
	int x, y, w, h;              /* the display, in pixels from the desktop's top-left */
	int desk_w, desk_h;          /* the whole desktop: bounding box of all displays */
};

/*
 * Text form, used on the control socket and in the state file:
 *   all                                 the whole desktop
 *   DP-2                                chosen but not connected: whole desktop for now
 *   DP-2 1920x1080+1920+0 3840x1080     WxH+X+Y of the display, then the desktop size
 * Returns false with *err set if the text is not valid.
 */
bool display_parse(const char *s, struct display_target *t, const char **err);
void display_format(const struct display_target *t, char *buf, size_t len);
bool display_equal(const struct display_target *a, const struct display_target *b);

/*
 * The part of an absolute axis 0..axis_max that lands on the display, as
 * out = { x_lo, y_lo, x_hi, y_hi }; the whole range when it is not placed.
 */
void display_output_range(const struct display_target *t, int axis_max, int out[4]);

/*
 * Answers one control request, "get" or "set <display>", with "ok <display>"
 * or "error <reason>". Returns true if it changed *cur.
 */
bool display_request(struct display_target *cur, const char *req, char *reply, size_t len);

/* $XDG_STATE_HOME/bosto-driver/display, where the choice survives restarts. */
void display_state_path(char *buf, size_t len);

/* Returns 1 if loaded, 0 if there is no file, -1 if it is invalid (*err set). */
int display_load(const char *path, struct display_target *t, const char **err);

/* Returns 0, or -1 with errno set. */
int display_save(const char *path, const struct display_target *t);

#endif

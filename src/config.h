#ifndef BOSTO_CONFIG_H
#define BOSTO_CONFIG_H

#include <stdbool.h>
#include <stdio.h>

#include "protocol.h"
#include "tracker.h"

enum action_type {
	ACT_NONE,
	ACT_KEYS,   /* key combo, pressed in order and released in reverse */
	ACT_MOUSE,  /* mouse button */
	ACT_SCROLL, /* one wheel step per press; code[0] is +1 (up) or -1 (down) */
	ACT_STYLUS, /* native pen button (BTN_STYLUS*), pen buttons only */
};

#define ACTION_MAX_CODES 6

struct action {
	enum action_type type;
	int n;
	int code[ACTION_MAX_CODES];
};

enum pen_mode {
	MODE_TABLET, /* real tablet pen: pressure and tilt; apps draw the cursor */
	MODE_MOUSE,  /* absolute mouse: normal cursor everywhere, no pressure */
};

struct config {
	enum pen_mode mode;
	struct action key[T501_NUM_KEYS]; /* physical order: key1 = key[0] */
	struct action pen_lower, pen_upper;
	struct tracker_config tracker;
	double width_mm, height_mm;       /* full drawing surface */
	double aspect;                    /* crop surface to this ratio, 0 = off */
	int tip_percent;                  /* pressure at first contact, % of range */
	double click_slop_mm;             /* < 0: pick by mode */
	bool area_set;
};

void config_defaults(struct config *c);

/* Returns 0, or -1 if the file could not be read or had errors (logged). */
int config_load(struct config *c, const char *path);

/* Applies derived settings (tip pressure, aspect crop). Call after loading. */
void config_finalize(struct config *c);

/* Default config path ($XDG_CONFIG_HOME/bosto-driver/config). */
void config_default_path(char *buf, size_t len);

/* Writes the effective configuration in config-file syntax. */
void config_print(const struct config *c, FILE *f);

/* Physical size of the active area, for the virtual device's resolution. */
void config_active_size_mm(const struct config *c, double *w, double *h);

/* Applies one 'name = value' setting. Returns false with err filled in. */
bool config_set(struct config *c, const char *name, const char *value, char *err, size_t errlen);

int action_parse(const char *s, struct action *a, char *err, size_t errlen);
void action_format(const struct action *a, char *buf, size_t len);

/* Every key code an action could produce, for registering with uinput. */
const int *config_known_keycodes(size_t *n);

#endif

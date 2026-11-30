/*
 * Turns the tablet's raw report stream into the logical state of the pen and
 * express keys. Pure logic with no I/O, so it can be replayed in tests.
 */
#ifndef BOSTO_TRACKER_H
#define BOSTO_TRACKER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "protocol.h"

/*
 * Range of the virtual device's X/Y axes. Finer than the tablet's 12 bits, so
 * that confining the pen to one of several displays keeps full precision.
 */
#define PEN_AXIS_MAX     32767
#define PEN_PRESSURE_MAX 2047

struct tracker_config {
	int area[4];          /* raw x0 y0 x1 y1 mapped onto the full output range */
	int pressure_rest;    /* initial raw pressure with no force (then tracked) */
	int pressure_full;    /* raw pressure at full force */
	int tip_pressure;     /* output pressure at first contact, 0..PEN_PRESSURE_MAX */
	int click_force;      /* raw force that makes a click; half of it releases */
	double pressure_gamma;
	int prox_timeout_ms;  /* silence after which the pen counts as gone */
	double click_slop_mm; /* hold the position at a press until the pen moves this far */
	double mm_per_unit_x, mm_per_unit_y; /* raw coordinate scale */
};

struct pen_output {
	bool in_prox;
	bool touch;
	bool button_lower, button_upper;
	int x, y;             /* within tracker.out, 0..PEN_AXIS_MAX */
	int pressure;         /* 0..PEN_PRESSURE_MAX */
	int tilt_x, tilt_y;   /* degrees */
};

struct tracker {
	struct tracker_config cfg;
	int out[4];           /* output x0 y0 x1 y1 the area maps onto (one display or all) */
	struct pen_output pen;
	uint16_t keys;        /* hardware key bits currently held */
	double rest;          /* tracked raw pressure with no force applied */
	uint8_t last[T501_REPORT_MINLEN];
	bool have_last;
	bool suppress_stale;  /* drop the tablet's delayed repeat after a timeout */
	uint64_t last_ms;
	bool anchored;        /* position held at the press point (click slop) */
	int anchor_raw_x, anchor_raw_y, anchor_x, anchor_y;
};

void tracker_init(struct tracker *t, const struct tracker_config *cfg);

/* Maps the active area onto out = { x0, y0, x1, y1 } within 0..PEN_AXIS_MAX. */
void tracker_set_output(struct tracker *t, const int out[4]);

/* Feed one raw report. Returns false if it was not a vendor-mode report. */
bool tracker_feed(struct tracker *t, const uint8_t *buf, size_t len, uint64_t now_ms);

/* Milliseconds until tracker_expire() must run, or -1 if no timer is pending. */
int tracker_next_timeout(const struct tracker *t, uint64_t now_ms);

/* Ends proximity if the pen has been silent for prox_timeout_ms. */
void tracker_expire(struct tracker *t, uint64_t now_ms);

#endif

#include "tracker.h"

#include <math.h>
#include <string.h>

void tracker_init(struct tracker *t, const struct tracker_config *cfg)
{
	memset(t, 0, sizeof(*t));
	t->cfg = *cfg;
	t->out[2] = t->out[3] = PEN_AXIS_MAX;
	t->rest = cfg->pressure_rest;
}

static void pen_gone(struct tracker *t)
{
	memset(&t->pen, 0, sizeof(t->pen));
	t->anchored = false;
}

static int clamp(int v, int lo, int hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

/* Maps raw lo..hi onto out_lo..out_hi, clamping beyond the ends. */
static int map_axis(int raw, int lo, int hi, int out_lo, int out_hi)
{
	if (hi <= lo)
		return out_lo;
	long long span = out_hi - out_lo;
	long long v = ((long long)(raw - lo) * span + (hi - lo) / 2) / (hi - lo);
	if (v < 0)
		v = 0;
	if (v > span)
		v = span;
	return out_lo + (int)v;
}

static int map_x(const struct tracker *t, int raw)
{
	return map_axis(raw, t->cfg.area[0], t->cfg.area[2], t->out[0], t->out[2]);
}

static int map_y(const struct tracker *t, int raw)
{
	return map_axis(raw, t->cfg.area[1], t->cfg.area[3], t->out[1], t->out[3]);
}

void tracker_set_output(struct tracker *t, const int out[4])
{
	memcpy(t->out, out, sizeof(t->out));
	if (t->anchored) { /* a click in progress is released where the new mapping puts it */
		t->anchor_x = map_x(t, t->anchor_raw_x);
		t->anchor_y = map_y(t, t->anchor_raw_y);
	}
}

/*
 * The no-force pressure reading differs between pens and drifts a little, so
 * follow it while hovering: move up quickly (a higher raw value always means
 * less force) and down very slowly, because readings right after lifting the
 * pen are still settling.
 */
static void track_rest(struct tracker *t, int raw)
{
	double d = raw - t->rest;

	t->rest += d * (d > 0 ? 0.2 : 0.002);
	if (t->rest < t->cfg.pressure_full + 100)
		t->rest = t->cfg.pressure_full + 100;
}

/* Output pressure for a given force, from tip_pressure at release to full. */
static int touch_pressure(const struct tracker *t, double force)
{
	double release = t->cfg.click_force / 2.0;
	double span = t->rest - t->cfg.pressure_full - release;
	double n = span > 0 ? (force - release) / span : 0;

	if (n < 0)
		n = 0;
	if (n > 1)
		n = 1;
	if (t->cfg.pressure_gamma > 0 && t->cfg.pressure_gamma != 1.0)
		n = pow(n, t->cfg.pressure_gamma);

	int tip = t->cfg.tip_pressure;
	return tip + (int)lround(n * (PEN_PRESSURE_MAX - tip));
}

/*
 * The nib slides up to ~1.2 mm during a tap. Seen as a mouse, that is a
 * press-move-release, which apps treat as a tiny drag (e.g. dragging selected
 * text instead of deselecting it). So hold the position at the press point
 * until the pen has clearly moved away, and release at that point too.
 */
static void apply_click_slop(struct tracker *t, const struct t501_report *r, bool was_touching)
{
	struct pen_output *p = &t->pen;

	if (t->cfg.click_slop_mm <= 0) {
		t->anchored = false;
		return;
	}
	if (p->touch && !was_touching) {
		t->anchored = true;
		t->anchor_raw_x = r->x;
		t->anchor_raw_y = r->y;
		t->anchor_x = p->x;
		t->anchor_y = p->y;
	} else if (p->touch && t->anchored) {
		double dx = (r->x - t->anchor_raw_x) * t->cfg.mm_per_unit_x;
		double dy = (r->y - t->anchor_raw_y) * t->cfg.mm_per_unit_y;
		if (dx * dx + dy * dy > t->cfg.click_slop_mm * t->cfg.click_slop_mm)
			t->anchored = false;
	} else if (!p->touch && !was_touching) {
		t->anchored = false;
	}

	if (t->anchored) {
		p->x = t->anchor_x;
		p->y = t->anchor_y;
		if (!p->touch) /* this report is the release: keep it at the anchor */
			t->anchored = false;
	}
}

bool tracker_feed(struct tracker *t, const uint8_t *buf, size_t len, uint64_t now_ms)
{
	struct t501_report r;

	if (!t501_parse(buf, len, &r))
		return false;

	/*
	 * A verbatim copy of the previous report, or one carrying the sentinel
	 * pressure at the previous position, is the tablet's farewell after the
	 * pen left. Only meaningful once our own timeout already ended
	 * proximity; during normal use identical reports just mean "pen held
	 * still".
	 */
	bool stale = false;
	if (t->have_last) {
		bool same_pos = memcmp(buf + 1, t->last + 1, 4) == 0;
		stale = memcmp(buf + 1, t->last + 1, T501_REPORT_MINLEN - 1) == 0 ||
			(same_pos && r.pressure == T501_PRESSURE_SENTINEL);
	}
	memcpy(t->last, buf, T501_REPORT_MINLEN);
	t->have_last = true;

	/* Key bits are always current, even in reports sent with the pen away. */
	t->keys = r.keys;

	if (t->suppress_stale) {
		if (stale)
			return true;
		t->suppress_stale = false;
	}
	t->last_ms = now_ms;

	if (r.state == PEN_OUT) {
		pen_gone(t);
		return true;
	}

	struct pen_output *p = &t->pen;
	p->in_prox = true;
	p->x = map_x(t, r.x);
	p->y = map_y(t, r.y);
	p->tilt_x = clamp(r.tilt_x, -90, 90);
	p->tilt_y = clamp(r.tilt_y, -90, 90);
	p->button_lower = r.button_lower;
	p->button_upper = r.button_upper;

	/*
	 * Contact comes from pressure alone. The tablet's own "touching" flag
	 * is really "strong signal": it stays on with the pen a millimetre above
	 * the surface (so drags never let go and repeated taps merge into one
	 * press) and drops out when pressing hard with a tilted pen. The raw
	 * pressure also sags by up to ~60 units just from hovering close, so
	 * a click needs more force than that, and releasing needs half of it so
	 * the tip does not chatter.
	 */
	bool was_touching = p->touch;
	double force = t->rest - r.pressure;
	double need = was_touching ? t->cfg.click_force / 2.0 : t->cfg.click_force;

	if (force >= need) {
		p->touch = true;
		p->pressure = touch_pressure(t, force);
	} else {
		p->touch = false;
		p->pressure = 0;
		if (r.state == PEN_HOVER)
			track_rest(t, r.pressure);
	}
	apply_click_slop(t, &r, was_touching);
	return true;
}

int tracker_next_timeout(const struct tracker *t, uint64_t now_ms)
{
	if (!t->pen.in_prox)
		return -1;
	uint64_t deadline = t->last_ms + (uint64_t)t->cfg.prox_timeout_ms;
	return now_ms >= deadline ? 0 : (int)(deadline - now_ms);
}

void tracker_expire(struct tracker *t, uint64_t now_ms)
{
	if (!t->pen.in_prox || tracker_next_timeout(t, now_ms) > 0)
		return;
	pen_gone(t);
	t->suppress_stale = true;
}

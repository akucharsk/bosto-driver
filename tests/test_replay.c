/*
 * Replays raw reports captured from a real tablet through the protocol parser
 * and tracker, and checks the resulting pen/key behaviour. Also covers config
 * parsing.
 *
 *   tests/test_replay tests/data
 */
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "config.h"
#include "control.h"
#include "display.h"
#include "protocol.h"
#include "tracker.h"

/* A distance in raw tablet units, in output (virtual device) units. */
#define OUT(raw) ((raw) * PEN_AXIS_MAX / T501_AXIS_MAX)

static int failures;

#define CHECK(cond, ...)                                                                  \
	do {                                                                              \
		if (!(cond)) {                                                            \
			failures++;                                                       \
			printf("  FAIL %s:%d: ", __FILE__, __LINE__);                     \
			printf(__VA_ARGS__);                                              \
			printf("\n");                                                     \
		}                                                                         \
	} while (0)

struct sample {
	uint64_t ms;
	uint8_t b[T501_REPORT_MINLEN];
};

static struct sample *load(const char *path, size_t *count)
{
	FILE *f = fopen(path, "r");
	if (!f) {
		perror(path);
		exit(2);
	}
	size_t cap = 1024, n = 0;
	struct sample *s = malloc(cap * sizeof(*s));
	char line[256];
	while (fgets(line, sizeof(line), f)) {
		if (line[0] == '#' || line[0] == '\n')
			continue;
		unsigned long long ms;
		char hex[64];
		if (sscanf(line, "%llu %63s", &ms, hex) != 2 || strlen(hex) != 2 * T501_REPORT_MINLEN)
			continue;
		if (n == cap)
			s = realloc(s, (cap *= 2) * sizeof(*s));
		s[n].ms = ms;
		for (int i = 0; i < T501_REPORT_MINLEN; i++)
			sscanf(hex + 2 * i, "%2hhx", &s[n].b[i]);
		n++;
	}
	fclose(f);
	*count = n;
	return s;
}

struct stats {
	int prox_in, touch_down, phantoms;
	int lower_presses, upper_presses;
	int key_seq[64], key_seq_len;
	int max_pressure, min_touch_pressure;
	int max_x, max_y, min_x, min_y;
	struct pen_output prev;
	uint16_t prev_keys;
	bool bad_state;
	uint64_t touch_ms[256];
	int n_touch_ms;
	/* per click: press point, how far the pointer moved, taps vs drags */
	int press_x, press_y, max_move;
	int press_rx, press_ry;
	double max_raw_mm;
	uint64_t press_ms;
	int taps, taps_moved, drags, quick_strokes, quick_strokes_frozen;
};

/*
 * stale: this sample is the tablet's farewell after the pen left (a verbatim
 * repeat after a long gap, or the sentinel-pressure report right after it).
 * The pen must never enter proximity or touch down because of one.
 */
/* raw: the sample just fed (NULL for timeouts), to measure real pen travel. */
static void observe(struct stats *st, const struct tracker *tr, bool stale, uint64_t ms,
		    const uint8_t *raw)
{
	const struct pen_output *p = &tr->pen, *o = &st->prev;
	int rx = raw ? (raw[1] << 8 | raw[2]) & 0x0fff : 0, ry = raw ? (raw[3] << 8 | raw[4]) & 0x0fff : 0;

	if (p->touch && !p->in_prox)
		st->bad_state = true;
	if (p->in_prox && !o->in_prox) {
		st->prox_in++;
		st->phantoms += stale;
	}
	if (p->touch && !o->touch) {
		st->press_x = p->x;
		st->press_y = p->y;
		st->press_ms = ms;
		st->max_move = 0;
		st->press_rx = rx;
		st->press_ry = ry;
		st->max_raw_mm = 0;
	}
	if (raw && p->touch) {
		double dx = (rx - st->press_rx) * tr->cfg.mm_per_unit_x;
		double dy = (ry - st->press_ry) * tr->cfg.mm_per_unit_y;
		double d = sqrt(dx * dx + dy * dy);
		if (d > st->max_raw_mm)
			st->max_raw_mm = d;
	}
	if (p->in_prox && (p->touch || o->touch)) { /* includes the release report */
		int d = abs(p->x - st->press_x) + abs(p->y - st->press_y);
		if (d > st->max_move)
			st->max_move = d;
	}
	if (!p->touch && o->touch) {
		bool quick = ms - st->press_ms < 250;
		if (quick && st->max_raw_mm <= 1.2) {
			st->taps++;
			st->taps_moved += st->max_move > 0;
		} else if (quick && st->max_raw_mm > 3) {
			st->quick_strokes++;
			st->quick_strokes_frozen += st->max_move == 0;
		} else if (st->max_move > OUT(100)) {
			st->drags++;
		}
	}
	if (p->touch && !o->touch) {
		st->touch_down++;
		st->phantoms += stale;
		if (st->n_touch_ms < 256)
			st->touch_ms[st->n_touch_ms++] = ms;
	}
	if (p->touch) {
		if (p->pressure > st->max_pressure)
			st->max_pressure = p->pressure;
		if (p->pressure < st->min_touch_pressure)
			st->min_touch_pressure = p->pressure;
	}
	if (p->in_prox) {
		if (p->x > st->max_x) st->max_x = p->x;
		if (p->y > st->max_y) st->max_y = p->y;
		if (p->x < st->min_x) st->min_x = p->x;
		if (p->y < st->min_y) st->min_y = p->y;
	}
	st->lower_presses += p->button_lower && !o->button_lower;
	st->upper_presses += p->button_upper && !o->button_upper;

	uint16_t pressed = tr->keys & ~st->prev_keys;
	for (int i = 0; i < T501_NUM_KEYS; i++)
		if ((pressed & (1u << T501_KEY_BIT[i])) && st->key_seq_len < 64)
			st->key_seq[st->key_seq_len++] = i + 1;

	st->prev = *p;
	st->prev_keys = tr->keys;
}

static void replay(const struct sample *s, size_t n, struct stats *st)
{
	struct config cfg;
	struct tracker tr;

	config_defaults(&cfg);
	config_finalize(&cfg);
	tracker_init(&tr, &cfg.tracker);
	memset(st, 0, sizeof(*st));
	st->min_touch_pressure = 1 << 30;
	st->min_x = st->min_y = 1 << 30;

	bool prev_repeat = false;
	for (size_t i = 0; i < n; i++) {
		/* The main loop wakes up when the proximity timer is due. */
		if (tracker_next_timeout(&tr, s[i].ms) == 0) {
			uint64_t due = tr.last_ms + (uint64_t)cfg.tracker.prox_timeout_ms;
			tracker_expire(&tr, due);
			observe(st, &tr, false, due, NULL);
		}
		bool repeat = i > 0 && s[i].ms - s[i - 1].ms >= 150 &&
			      memcmp(s[i].b + 1, s[i - 1].b + 1, T501_REPORT_MINLEN - 1) == 0;
		bool sentinel = prev_repeat && (s[i].b[5] << 8 | s[i].b[6]) == T501_PRESSURE_SENTINEL;
		CHECK(tracker_feed(&tr, s[i].b, T501_REPORT_MINLEN, s[i].ms),
		      "sample %zu is not a full-area report", i);
		observe(st, &tr, repeat || sentinel, s[i].ms, s[i].b);
		prev_repeat = repeat;
	}
	uint64_t end = n ? s[n - 1].ms + 10000 : 0;
	tracker_expire(&tr, end);
	observe(st, &tr, false, end, NULL);
}

/*
 * Reports the tablet repeats verbatim after going quiet when the pen leaves,
 * still claiming the pen is in range: the case that causes phantom clicks.
 */
static int count_stale_in_range(const struct sample *s, size_t n)
{
	int c = 0;
	for (size_t i = 1; i < n; i++)
		if (s[i].ms - s[i - 1].ms >= 150 && (s[i].b[10] & 3) != 3 &&
		    memcmp(s[i].b + 1, s[i - 1].b + 1, T501_REPORT_MINLEN - 1) == 0)
			c++;
	return c;
}

static int stale_total;

static void test_capture(const char *dir, const char *name)
{
	char path[1024];
	size_t n;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	struct sample *s = load(path, &n);
	struct stats st;
	replay(s, n, &st);

	printf("%s: %zu reports, %d proximity entries, %d touches (%d taps, %d quick strokes, %d drags), "
	       "x %d..%d, y %d..%d, pressure %d..%d, lower button %d, keys",
	       name, n, st.prox_in, st.touch_down, st.taps, st.quick_strokes, st.drags, st.min_x, st.max_x, st.min_y,
	       st.max_y, st.min_touch_pressure, st.max_pressure, st.lower_presses);
	for (int i = 0; i < st.key_seq_len; i++)
		printf(" %d", st.key_seq[i]);
	printf("\n");

	CHECK(n > 1000, "too few samples");
	CHECK(!st.bad_state, "touch reported while out of proximity");
	CHECK(st.phantoms == 0, "%d phantom proximity/touch events from stale reports", st.phantoms);
	stale_total += count_stale_in_range(s, n);
	CHECK(st.touch_down > 0, "no touches");
	CHECK(st.min_touch_pressure >= PEN_PRESSURE_MAX * 5 / 100,
	      "touch pressure %d below libinput's tip threshold", st.min_touch_pressure);
	CHECK(st.max_pressure >= PEN_PRESSURE_MAX * 9 / 10, "full force only reached %d",
	      st.max_pressure);
	CHECK(!st.prev.in_prox && !st.prev.touch, "pen still active after the capture ended");

	if (strstr(name, "corners")) {
		/* The user hovered in all four corners of the full surface. */
		CHECK(st.min_x <= OUT(50) && st.max_x >= OUT(4045), "x range %d..%d", st.min_x,
		      st.max_x);
		CHECK(st.min_y <= OUT(50) && st.max_y >= OUT(3990), "y range %d..%d", st.min_y,
		      st.max_y);
		CHECK(st.lower_presses >= 1, "lower pen button never seen");
		/* ...and pressed every express key once, in physical order. */
		CHECK(st.key_seq_len == T501_NUM_KEYS, "saw %d key presses", st.key_seq_len);
		for (int i = 0; i < st.key_seq_len && i < T501_NUM_KEYS; i++)
			CHECK(st.key_seq[i] == i + 1, "key press %d decoded as key%d", i + 1,
			      st.key_seq[i]);
		/*
		 * 104.3-112.4 s: dwelling at three corners of the mobile area. The
		 * tablet's flag claims "touching" much of that time, but there is
		 * no real force, so it must not click.
		 */
		for (int i = 0; i < st.n_touch_ms; i++)
			CHECK(st.touch_ms[i] < 104300 || st.touch_ms[i] > 112400,
			      "click at %llu ms while hovering at the mobile-area corners",
			      (unsigned long long)st.touch_ms[i]);
	}
	/* Default (mouse) mode: a tap is a press and release on the same pixel. */
	CHECK(st.taps_moved == 0, "%d of %d taps moved the pointer between press and release",
	      st.taps_moved, st.taps);
	CHECK(st.quick_strokes_frozen == 0, "%d of %d quick strokes never moved the pointer",
	      st.quick_strokes_frozen, st.quick_strokes);
	if (strstr(name, "mouse-taps-drags")) {
		CHECK(st.taps >= 40, "only %d taps recognised", st.taps);
		CHECK(st.drags >= 6, "only %d drags still move the pointer", st.drags);
	}
	if (strstr(name, "taps-near")) {
		/*
		 * ~10 quick taps with the pen kept just above the surface: the flag
		 * never drops, but every tap must still be its own click.
		 */
		int taps = 0;
		for (int i = 0; i < st.n_touch_ms; i++)
			taps += st.touch_ms[i] >= 217000 && st.touch_ms[i] <= 222500;
		CHECK(taps >= 9 && taps <= 12, "%d clicks for ~10 taps", taps);
	}
	free(s);
}

static void test_parse(void)
{
	/* Touching at (2591,2567), raw pressure 1136, keys 1 and 12 held. */
	const uint8_t touch[T501_REPORT_MINLEN] = { 0x06, 0x0a, 0x1f, 0x0a, 0x07, 0x04, 0x70, 0x06,
						    0x86, 0x02, 0x05, 0xfb, 0x31, 0xde, 0xce, 0x69,
						    0x69 };
	struct t501_report r;
	CHECK(t501_parse(touch, sizeof(touch), &r), "parse failed");
	CHECK(r.x == 2591 && r.y == 2567 && r.pressure == 1136, "axes %u %u %u", r.x, r.y,
	      r.pressure);
	CHECK(r.state == PEN_TOUCH, "state %d", r.state);
	CHECK(r.tilt_x == -34 && r.tilt_y == -50, "tilt %d %d", r.tilt_x, r.tilt_y);
	CHECK(r.keys == ((1u << 9) | (1u << 2)), "keys %03x", r.keys);
	CHECK(!r.button_lower && !r.button_upper, "buttons");

	uint8_t b[T501_REPORT_MINLEN];
	memcpy(b, touch, sizeof(b));
	b[9] = 0x04;
	b[10] = 0x0a;
	CHECK(t501_parse(b, sizeof(b), &r) && r.button_lower && r.state == PEN_HOVER, "lower");
	b[9] = 0x06;
	b[10] = 0x0f;
	CHECK(t501_parse(b, sizeof(b), &r) && r.button_upper && r.state == PEN_OUT, "upper/out");
	b[0] = 0x09;
	CHECK(!t501_parse(b, sizeof(b), &r) && t501_is_stock_report(b, sizeof(b)), "stock id");
	CHECK(!t501_parse(touch, 10, &r), "short report accepted");
}

static void make_report(uint8_t *b, int x, int y, int pressure, uint8_t state, uint8_t signal)
{
	static const uint8_t base[T501_REPORT_MINLEN] = { 0x06, 0, 0, 0, 0, 0, 0, 0x06, 0x86,
							  0x02, 0, 0xff, 0x33, 0x20, 0x10, 0, 0 };
	memcpy(b, base, sizeof(base));
	b[1] = (uint8_t)(x >> 8);
	b[2] = (uint8_t)x;
	b[3] = (uint8_t)(y >> 8);
	b[4] = (uint8_t)y;
	b[5] = (uint8_t)(pressure >> 8);
	b[6] = (uint8_t)pressure;
	b[10] = state;
	b[15] = b[16] = signal;
}

/* Quirks first seen in a live session (live log rows 7385-7434 and 10252-10351). */
static void test_live_quirks(void)
{
	struct config cfg;
	struct tracker tr;
	uint8_t b[T501_REPORT_MINLEN];
	struct t501_report r;
	uint64_t ms = 0;

	/* Beyond the top edge: y = 0xf000 | distance must clamp to 0, not 4095. */
	make_report(b, 3063, 0xf00a, 1599, 0x05, 83);
	CHECK(t501_parse(b, sizeof(b), &r) && r.y == 0 && r.x == 3063, "edge y=%u", r.y);
	make_report(b, 0xf003, 0x1234, 1599, 0x0a, 50);
	CHECK(t501_parse(b, sizeof(b), &r) && r.x == 0 && r.y == T501_AXIS_MAX, "edge x=%u y=%u",
	      r.x, r.y);

	config_defaults(&cfg);
	config_finalize(&cfg);
	tracker_init(&tr, &cfg.tracker);

	/* Hovering, then pressing hard. */
	for (int i = 0; i < 20; i++) {
		make_report(b, 2343, 2089, 1640, 0x0a, 60);
		tracker_feed(&tr, b, sizeof(b), ms += 4);
	}
	make_report(b, 2343, 2089, 1060, 0x05, 98);
	tracker_feed(&tr, b, sizeof(b), ms += 4);
	CHECK(tr.pen.touch, "hard press not a touch");
	int strong = tr.pen.pressure;

	/* The tablet's flag drops to "hover" for 13 reports while still pressing hard. */
	for (int i = 0; i < 13; i++) {
		make_report(b, 2394, 2334, 1035 + 3 * i, 0x0a, 70);
		tracker_feed(&tr, b, sizeof(b), ms += 4);
		CHECK(tr.pen.touch, "stroke broken by flag dropout at report %d", i);
	}
	CHECK(tr.pen.pressure > strong / 2, "pressure collapsed during dropout: %d",
	      tr.pen.pressure);

	/* Lifting: pressure back near rest with the flag at hover releases. */
	make_report(b, 2394, 2334, 1592, 0x0a, 40);
	tracker_feed(&tr, b, sizeof(b), ms += 4);
	CHECK(!tr.pen.touch && tr.pen.in_prox, "lift did not release");

	/*
	 * Contact is pressure-based (default click_force 130, release at 65): the
	 * flag alone, with only hover-level force, is not a click.
	 */
	tracker_init(&tr, &cfg.tracker);
	for (int i = 0; i < 20; i++) {
		make_report(b, 1000, 1000, 1640, 0x0a, 60);
		tracker_feed(&tr, b, sizeof(b), ms += 4);
	}
	make_report(b, 1000, 1000, 1600, 0x05, 95);
	tracker_feed(&tr, b, sizeof(b), ms += 4);
	CHECK(!tr.pen.touch, "flag with 40 units of force clicked");
	make_report(b, 1000, 1000, 1500, 0x05, 105);
	tracker_feed(&tr, b, sizeof(b), ms += 4);
	CHECK(tr.pen.touch, "140 units of force did not click");
	make_report(b, 1000, 1000, 1565, 0x05, 100);
	tracker_feed(&tr, b, sizeof(b), ms += 4);
	CHECK(tr.pen.touch, "hysteresis: 75 units (>= 65) released too early");
	make_report(b, 1000, 1000, 1590, 0x05, 90);
	tracker_feed(&tr, b, sizeof(b), ms += 4);
	CHECK(!tr.pen.touch, "50 units of force kept the click while the flag says touch");
	CHECK(!config_set(&cfg, "click_force", "5", (char[64]){ 0 }, 64), "tiny click_force accepted");
}

/* Where libinput puts axis value v on a desktop axis of the given size. */
static double desk_pos(int v, int size)
{
	return (double)v * size / (PEN_AXIS_MAX + 1);
}

static void check_range_on_display(const char *spec)
{
	struct display_target t;
	const char *err = "";
	int out[4];

	CHECK(display_parse(spec, &t, &err), "'%s': %s", spec, err);
	display_output_range(&t, PEN_AXIS_MAX, out);
	int lo[2] = { t.x, t.y }, size[2] = { t.w, t.h }, desk[2] = { t.desk_w, t.desk_h };
	for (int a = 0; a < 2; a++) {
		int first = out[a], last = out[a + 2], hi = lo[a] + size[a];
		/* On the display, and tight: one step further is off it. */
		CHECK(desk_pos(first, desk[a]) >= lo[a] && desk_pos(last, desk[a]) < hi,
		      "%s axis %d: %d..%d spills off the display", spec, a, first, last);
		CHECK(first == 0 || desk_pos(first - 1, desk[a]) < lo[a], "%s axis %d starts late",
		      spec, a);
		CHECK(last == PEN_AXIS_MAX || desk_pos(last + 1, desk[a]) >= hi,
		      "%s axis %d ends early", spec, a);
	}
}

static void test_handler(void *ctx, const char *request, char *reply, size_t len)
{
	display_request(ctx, request, reply, len);
}

static void test_display(void)
{
	struct display_target t, u;
	const char *err = "";
	char buf[DISPLAY_TEXT_MAX], reply[CONTROL_MSG_MAX];

	CHECK(display_parse("all", &t, &err) && !t.name[0] && !t.placed, "all");
	CHECK(display_parse("DP-2", &t, &err) && strcmp(t.name, "DP-2") == 0 && !t.placed,
	      "display that is not connected");
	CHECK(display_parse(" DP-2 1920x1080+1920+0 3840x1080\n", &t, &err) && t.placed &&
		      t.x == 1920 && t.y == 0 && t.w == 1920 && t.h == 1080 && t.desk_w == 3840 &&
		      t.desk_h == 1080,
	      "placed display: %s", err);
	display_format(&t, buf, sizeof(buf));
	CHECK(strcmp(buf, "DP-2 1920x1080+1920+0 3840x1080") == 0, "format gave '%s'", buf);
	static const char *const bad[] = {
		"", "DP-2 1920x1080+1921+0 3840x1080", "DP-2 1920x1080+0+0",
		"DP-2 1920x1080+-1+0 3840x1080", "DP-2 0x1080+0+0 3840x1080",
		"DP-2 1920x1080+0+0 3840x1080 junk", "DP-2 1920x1080+0+0x 3840x1080",
		"all 1920x1080+0+0 3840x1080", "DP-2 2147483647x1080+0+0 3840x1080",
		"DP-2 1920x1080+2147483647+0 3840x1080", "DP-2 1x1+0+0 200000x1080",
		"a-name-that-is-far-too-long-to-be-any-real-connector-name-at-all-really",
	};
	for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
		CHECK(!display_parse(bad[i], &t, &err), "accepted '%s'", bad[i]);
	char longest[DISPLAY_NAME_MAX + 1];
	memset(longest, 'x', DISPLAY_NAME_MAX);
	longest[DISPLAY_NAME_MAX] = '\0';
	CHECK(!display_parse(longest, &t, &err), "name of %d characters accepted", DISPLAY_NAME_MAX);
	longest[DISPLAY_NAME_MAX - 1] = '\0';
	CHECK(display_parse(longest, &t, &err) && strlen(t.name) == DISPLAY_NAME_MAX - 1,
	      "name of %d characters rejected", DISPLAY_NAME_MAX - 1);

	/* Displays of different sizes and offsets: each range stays on its display. */
	check_range_on_display("eDP-1 1366x768+0+312 5846x1440");
	check_range_on_display("DP-1 2560x1440+1366+0 5846x1440");
	check_range_on_display("HDMI-1 1920x1080+3926+180 5846x1440");
	check_range_on_display("eDP-1 1920x1080+0+0 3840x1080");
	check_range_on_display("DP-2 1920x1080+1920+0 3840x1080");
	check_range_on_display("DP-3 1080x1920+0+0 1080x3000");

	/* Requests from bosto-display. */
	struct display_target cur = { 0 };
	CHECK(!display_request(&cur, "get", reply, sizeof(reply)) && strcmp(reply, "ok all") == 0,
	      "get: '%s'", reply);
	CHECK(display_request(&cur, "set DP-2 1920x1080+1920+0 3840x1080", reply, sizeof(reply)) &&
		      strcmp(reply, "ok DP-2 1920x1080+1920+0 3840x1080") == 0 && cur.placed,
	      "set: '%s'", reply);
	CHECK(!display_request(&cur, "set DP-2 1920x1080+1920+0 3840x1080", reply, sizeof(reply)),
	      "setting the same display again counted as a change");
	CHECK(!display_request(&cur, "set DP-2 9999x1080+0+0 3840x1080", reply, sizeof(reply)) &&
		      strncmp(reply, "error ", 6) == 0 && cur.placed && cur.x == 1920,
	      "invalid set: '%s'", reply);
	CHECK(!display_request(&cur, "frobnicate", reply, sizeof(reply)) &&
		      strncmp(reply, "error ", 6) == 0,
	      "unknown request: '%s'", reply);
	CHECK(display_request(&cur, "set all", reply, sizeof(reply)) && !cur.name[0],
	      "set all: '%s'", reply);

	/* The tracker maps the whole active area onto the chosen display. */
	struct config cfg;
	struct tracker tr;
	uint8_t b[T501_REPORT_MINLEN];
	uint64_t ms = 0;
	int out[4];
	config_defaults(&cfg);
	config_finalize(&cfg);
	tracker_init(&tr, &cfg.tracker);
	display_parse("DP-2 1920x1080+1920+0 3840x1080", &t, &err);
	display_output_range(&t, PEN_AXIS_MAX, out);
	tracker_set_output(&tr, out);
	make_report(b, 0, 0, 1640, 0x0a, 60);
	tracker_feed(&tr, b, sizeof(b), ms += 4);
	CHECK(tr.pen.x == out[0] && tr.pen.y == 0 && desk_pos(tr.pen.x, 3840) >= 1920,
	      "top-left corner at %d,%d", tr.pen.x, tr.pen.y);
	make_report(b, T501_AXIS_MAX, T501_AXIS_MAX, 1640, 0x0a, 60);
	tracker_feed(&tr, b, sizeof(b), ms += 4);
	CHECK(tr.pen.x == PEN_AXIS_MAX && tr.pen.y == PEN_AXIS_MAX, "bottom-right corner at %d,%d",
	      tr.pen.x, tr.pen.y);
	display_parse("eDP-1 1920x1080+0+0 3840x1080", &t, &err);
	display_output_range(&t, PEN_AXIS_MAX, out);
	tracker_set_output(&tr, out);
	tracker_feed(&tr, b, sizeof(b), ms += 4);
	CHECK(desk_pos(tr.pen.x, 3840) < 1920 && tr.pen.x == out[2],
	      "right edge of the left display reaches x=%d", tr.pen.x);
	t.placed = false;
	display_output_range(&t, PEN_AXIS_MAX, out);
	CHECK(out[0] == 0 && out[1] == 0 && out[2] == PEN_AXIS_MAX && out[3] == PEN_AXIS_MAX,
	      "unplaced display is not the whole desktop");

	/* Switching display in the middle of a click releases it on the new display. */
	tracker_init(&tr, &cfg.tracker);
	for (int i = 0; i < 20; i++) {
		make_report(b, 2000, 2000, 1640, 0x0a, 60);
		tracker_feed(&tr, b, sizeof(b), ms += 4);
	}
	make_report(b, 2000, 2000, 1400, 0x05, 100);
	tracker_feed(&tr, b, sizeof(b), ms += 4);
	CHECK(tr.pen.touch && tr.anchored, "press not anchored");
	display_parse("DP-2 1920x1080+1920+0 3840x1080", &t, &err);
	display_output_range(&t, PEN_AXIS_MAX, out);
	tracker_set_output(&tr, out);
	make_report(b, 2000, 2000, 1640, 0x0a, 60);
	tracker_feed(&tr, b, sizeof(b), ms += 4);
	CHECK(!tr.pen.touch && tr.pen.x >= out[0] && tr.pen.x <= out[2],
	      "click released at x=%d, off the new display %d..%d", tr.pen.x, out[0], out[2]);

	/* The choice survives restarts. */
	char dir[] = "/tmp/bosto-test-XXXXXX", path[256], sock[256];
	CHECK(mkdtemp(dir) != NULL, "mkdtemp: %s", strerror(errno));
	snprintf(path, sizeof(path), "%s/state/bosto-driver/display", dir);
	CHECK(display_load(path, &u, &err) == 0, "missing state file not reported as missing");
	display_parse("DP-2 1920x1080+1920+0 3840x1080", &t, &err);
	CHECK(display_save(path, &t) == 0, "save: %s", strerror(errno));
	CHECK(display_load(path, &u, &err) == 1 && display_equal(&t, &u), "state file round trip");

	/* The control socket, end to end. */
	snprintf(sock, sizeof(sock), "%s/ctl.sock", dir);
	int lfd = control_listen(sock);
	CHECK(lfd >= 0, "listen: %s", strerror(errno));
	pid_t pid = fork();
	if (pid == 0) {
		char r[CONTROL_MSG_MAX];
		bool ok = control_request(sock, "set DP-1 2560x1440+0+0 2560x1440", r, sizeof(r),
					  2000) == 0 &&
			  strcmp(r, "ok DP-1 2560x1440+0+0 2560x1440") == 0;
		_exit(ok ? 0 : 1);
	}
	struct pollfd p = { .fd = lfd, .events = POLLIN };
	CHECK(poll(&p, 1, 2000) == 1, "no client connected");
	cur = (struct display_target){ 0 };
	control_serve(lfd, test_handler, &cur);
	int status = -1;
	waitpid(pid, &status, 0);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0 && cur.placed && cur.w == 2560,
	      "socket request failed");
	CHECK(control_listen(sock) < 0 && errno == EADDRINUSE, "second driver took over the socket");
	close(lfd);
	lfd = control_listen(sock); /* a crashed driver's socket is replaced */
	CHECK(lfd >= 0, "stale socket not replaced: %s", strerror(errno));
	close(lfd);
	errno = 0;
	CHECK(control_request(sock, "get", reply, sizeof(reply), 500) < 0 &&
		      (errno == ECONNREFUSED || errno == ENOENT),
	      "request to a dead driver: %s", strerror(errno));
	unlink(sock);
	unlink(path);
	snprintf(path, sizeof(path), "%s/state/bosto-driver", dir);
	rmdir(path);
	snprintf(path, sizeof(path), "%s/state", dir);
	rmdir(path);
	CHECK(rmdir(dir) == 0, "leftover files in %s", dir);
}

static void test_config(void)
{
	struct action a;
	char err[128];

	CHECK(action_parse("ctrl+shift+z", &a, err, sizeof(err)) == 0 && a.type == ACT_KEYS &&
		      a.n == 3,
	      "combo");
	CHECK(action_parse(" Scroll-Down ", &a, err, sizeof(err)) == 0 && a.type == ACT_SCROLL &&
		      a.code[0] == -1,
	      "scroll");
	CHECK(action_parse("mouse-right", &a, err, sizeof(err)) == 0 && a.type == ACT_MOUSE,
	      "mouse");
	CHECK(action_parse("none", &a, err, sizeof(err)) == 0 && a.type == ACT_NONE, "none");
	CHECK(action_parse("ctrl+bogus", &a, err, sizeof(err)) != 0, "bad key accepted");
	CHECK(action_parse("ctrl++", &a, err, sizeof(err)) != 0, "empty token accepted");

	char buf[128];
	action_parse("ctrl+alt+[", &a, err, sizeof(err));
	action_format(&a, buf, sizeof(buf));
	CHECK(strcmp(buf, "ctrl+alt+bracketleft") == 0, "format gave '%s'", buf);

	/* A 16:9 crop of a 10x6" surface keeps full width and trims top/bottom. */
	struct config c;
	config_defaults(&c);
	c.aspect = 16.0 / 9.0;
	config_finalize(&c);
	const int *ar = c.tracker.area;
	double w, h;
	config_active_size_mm(&c, &w, &h);
	CHECK(ar[0] == 0 && ar[2] == T501_AXIS_MAX && ar[1] > 0 && ar[3] < T501_AXIS_MAX,
	      "area %d %d %d %d", ar[0], ar[1], ar[2], ar[3]);
	CHECK(w / h > 1.77 && w / h < 1.79, "aspect %f", w / h);
	CHECK(c.tracker.tip_pressure > PEN_PRESSURE_MAX * 5 / 100, "tip pressure %d",
	      c.tracker.tip_pressure);
}

int main(int argc, char **argv)
{
	const char *dir = argc > 1 ? argv[1] : "tests/data";

	test_parse();
	test_config();
	test_live_quirks();
	test_display();

	DIR *d = opendir(dir);
	if (!d) {
		perror(dir);
		return 2;
	}
	struct dirent *de;
	int captures = 0;
	while ((de = readdir(d))) {
		if (strstr(de->d_name, ".txt")) {
			test_capture(dir, de->d_name);
			captures++;
		}
	}
	closedir(d);
	CHECK(captures >= 2, "expected the capture files in %s", dir);
	CHECK(stale_total >= 3, "captures should exercise stale in-range reports (found %d)",
	      stale_total);
	printf("stale in-range repeats replayed without phantoms: %d\n", stale_total);

	printf("%s (%d failure%s)\n", failures ? "FAILED" : "OK", failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}

/*
 * bosto-driver: userspace driver for the Bosto / SZ PING-IT "[T501] Driver
 * Inside Tablet" (USB 08f2:6811) that makes the whole drawing surface usable
 * on Linux instead of only the small mobile area.
 */
#include <errno.h>
#include <getopt.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/signalfd.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "config.h"
#include "control.h"
#include "display.h"
#include "log.h"
#include "protocol.h"
#include "tablet.h"
#include "tracker.h"
#include "vdev.h"
#include "version.h"


enum session_end { END_UNPLUGGED, END_QUIT, END_FATAL };

struct options {
	const char *config_path;
	bool dump;
	bool once;
};

struct driver {
	const struct config *cfg;
	const struct options *opt;
	int sig_fd, ino_fd, ctl_fd;
	char ctl_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
	char state_path[4096];
	struct display_target display; /* where the pen goes, set by bosto-display */
	struct tracker *tr;            /* the connected tablet's, or NULL */
};

static uint64_t now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void dump_output(const struct tracker *tr)
{
	const struct pen_output *p = &tr->pen;

	if (!p->in_prox)
		printf(" -> out\n");
	else
		printf(" -> %s x=%5d y=%5d p=%4d rest=%.0f\n", p->touch ? "TOUCH" : "hover", p->x, p->y,
		       p->pressure, tr->rest);
}

/* One line per report: time, raw bytes, decoded fields, and what was emitted. */
static void dump_report(uint64_t ms, const uint8_t *buf, ssize_t n, const char *node,
			const struct tracker *tr, bool fed)
{
	struct t501_report r;
	char hex[2 * T501_REPORT_MINLEN + 1] = "";

	for (ssize_t i = 0; i < n && i < T501_REPORT_MINLEN; i++)
		snprintf(hex + 2 * i, 3, "%02x", buf[i]);
	printf("%8llu %s %s", (unsigned long long)ms, node, hex);
	if (!t501_parse(buf, (size_t)n, &r)) {
		printf(" (not a full-area report)\n");
	} else {
		static const char *const state[] = { "out  ", "hover", "touch" };
		printf("  %s x=%4u y=%4u p=%4u sig=%3u tilt=%+3d,%+3d btn=%c%c keys=%03x", state[r.state],
		       r.x, r.y, r.pressure, r.signal, r.tilt_x, r.tilt_y, r.button_lower ? 'L' : '-',
		       r.button_upper ? 'U' : '-', r.keys);
		if (fed)
			dump_output(tr);
		else
			printf("\n");
	}
	fflush(stdout);
}

static void describe_display(const struct display_target *t, char *buf, size_t len)
{
	if (!t->name[0])
		snprintf(buf, len, "all displays");
	else if (!t->placed)
		snprintf(buf, len, "%s, which is not connected (all displays until it is back)", t->name);
	else
		snprintf(buf, len, "%s (%dx%d at %d,%d of a %dx%d desktop)", t->name, t->w, t->h, t->x,
			 t->y, t->desk_w, t->desk_h);
}

static void apply_display(struct driver *d)
{
	int out[4];

	if (!d->tr)
		return;
	display_output_range(&d->display, PEN_AXIS_MAX, out);
	tracker_set_output(d->tr, out);
}

static void handle_request(void *ctx, const char *request, char *reply, size_t len)
{
	struct driver *d = ctx;
	char what[DISPLAY_TEXT_MAX + 96];

	if (!display_request(&d->display, request, reply, len))
		return;
	describe_display(&d->display, what, sizeof(what));
	log_info("pen now covers %s", what);
	apply_display(d);
	if (display_save(d->state_path, &d->display) < 0)
		log_error("cannot remember the display choice in %s: %s", d->state_path,
			  strerror(errno));
}

static void serve_control(struct driver *d)
{
	control_serve(d->ctl_fd, handle_request, d);
}

static enum session_end run_session(struct tablet *tab, struct driver *d)
{
	const struct config *cfg = d->cfg;
	const struct options *opt = d->opt;
	struct vdev vd;
	struct tracker tr;
	uint64_t last_resync = 0, start = now_ms();

	if (vdev_create(&vd, cfg, tab->name, tab->version) < 0) {
		log_error("cannot create virtual devices via /dev/uinput: %s", strerror(errno));
		if (errno == EACCES || errno == EPERM)
			log_error("your user needs read/write access to /dev/uinput (see README)");
		return END_FATAL;
	}
	if (tablet_enable_full_area(tab) < 0)
		log_error("tablet did not accept the full-area command; it may stay in mobile mode");
	tracker_init(&tr, &cfg->tracker);
	d->tr = &tr;
	apply_display(d);
	log_info("driving '%s' (firmware %04x) via %d hidraw node(s): full drawing area active",
		 tab->name, tab->version, tab->n);

	enum session_end end = END_UNPLUGGED;
	const int sig = tab->n, ctl = tab->n + 1;
	for (;;) {
		struct pollfd pfd[TABLET_MAX_NODES + 2];
		for (int i = 0; i < tab->n; i++)
			pfd[i] = (struct pollfd){ .fd = tab->fd[i], .events = POLLIN };
		pfd[sig] = (struct pollfd){ .fd = d->sig_fd, .events = POLLIN };
		pfd[ctl] = (struct pollfd){ .fd = d->ctl_fd, .events = POLLIN };

		int timeout = tracker_next_timeout(&tr, now_ms());
		int ready = poll(pfd, (nfds_t)ctl + 1, timeout);
		if (ready < 0) {
			if (errno == EINTR)
				continue;
			log_error("poll: %s", strerror(errno));
			end = END_FATAL;
			break;
		}
		if (pfd[sig].revents & POLLIN) {
			end = END_QUIT;
			break;
		}
		if (pfd[ctl].revents & POLLIN)
			serve_control(d);

		bool gone = false;
		for (int i = 0; i < tab->n; i++) {
			if (pfd[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
				gone = true;
				continue;
			}
			if (!(pfd[i].revents & POLLIN))
				continue;
			for (;;) {
				uint8_t buf[64];
				ssize_t n = read(tab->fd[i], buf, sizeof(buf));
				if (n < 0) {
					if (errno != EAGAIN && errno != EINTR)
						gone = true;
					break;
				}
				if (n == 0)
					break;
				uint64_t now = now_ms();
				if (t501_is_stock_report(buf, (size_t)n)) {
					if (opt->dump)
						dump_report(now - start, buf, n, tab->node[i], &tr, false);
					/* Fell back to mobile mode, e.g. after a USB reset on resume. */
					if (now - last_resync > 1000) {
						log_info("tablet is back in mobile mode, re-enabling full area");
						tablet_enable_full_area(tab);
						last_resync = now;
					}
					continue;
				}
				bool fed = tracker_feed(&tr, buf, (size_t)n, now);
				if (fed)
					vdev_update(&vd, &tr.pen, tr.keys);
				if (opt->dump)
					dump_report(now - start, buf, n, tab->node[i], &tr, fed);
			}
		}
		if (gone)
			break;

		uint64_t now = now_ms();
		if (tracker_next_timeout(&tr, now) == 0) {
			tracker_expire(&tr, now);
			vdev_update(&vd, &tr.pen, tr.keys);
			if (opt->dump) {
				printf("%8llu timeout", (unsigned long long)(now - start));
				dump_output(&tr);
				fflush(stdout);
			}
		}
	}

	if (end == END_UNPLUGGED)
		log_info("tablet disconnected");
	d->tr = NULL;
	vdev_release_all(&vd);
	vdev_destroy(&vd);
	return end;
}

/*
 * Waits for something to change in /dev, a control request, or a timeout.
 * Returns true on quit.
 */
static bool wait_for_device(struct driver *d, int timeout_ms)
{
	struct pollfd pfd[3] = {
		{ .fd = d->sig_fd, .events = POLLIN },
		{ .fd = d->ino_fd, .events = POLLIN },
		{ .fd = d->ctl_fd, .events = POLLIN },
	};
	if (poll(pfd, 3, timeout_ms) <= 0)
		return false;
	if (pfd[0].revents & POLLIN)
		return true;
	if (pfd[2].revents & POLLIN)
		serve_control(d);
	if (pfd[1].revents & POLLIN) {
		char buf[4096];
		while (read(d->ino_fd, buf, sizeof(buf)) > 0)
			;
		/* Give udev a moment to finish permissions on the new nodes. */
		struct timespec ts = { 0, 300 * 1000 * 1000 };
		nanosleep(&ts, NULL);
	}
	return false;
}

static void usage(FILE *f)
{
	fprintf(f,
		"Usage: bosto-driver [options]\n"
		"\n"
		"Drives a Bosto / PING-IT [T501] tablet (USB 08f2:6811) so its whole\n"
		"drawing surface works, not just the mobile area. Use bosto-display to\n"
		"choose which display the pen covers.\n"
		"\n"
		"  -c, --config FILE   config file (default: $XDG_CONFIG_HOME/bosto-driver/config)\n"
		"  -d, --dump          print every raw report and how it was decoded\n"
		"  -1, --once          exit when the tablet is unplugged instead of waiting\n"
		"      --print-config  print the effective configuration and exit\n"
		"  -v, --verbose       more logging\n"
		"  -h, --help          this help\n"
		"  -V, --version       print version\n");
}

int main(int argc, char **argv)
{
	static const struct option longopts[] = {
		{ "config", required_argument, NULL, 'c' },
		{ "dump", no_argument, NULL, 'd' },
		{ "once", no_argument, NULL, '1' },
		{ "print-config", no_argument, NULL, 'P' },
		{ "verbose", no_argument, NULL, 'v' },
		{ "help", no_argument, NULL, 'h' },
		{ "version", no_argument, NULL, 'V' },
		{ 0 },
	};
	struct options opt = { 0 };
	bool print_config = false;
	int c;

	while ((c = getopt_long(argc, argv, "c:d1vhV", longopts, NULL)) != -1) {
		switch (c) {
		case 'c':
			opt.config_path = optarg;
			break;
		case 'd':
			opt.dump = true;
			break;
		case '1':
			opt.once = true;
			break;
		case 'P':
			print_config = true;
			break;
		case 'v':
			log_verbose = true;
			break;
		case 'h':
			usage(stdout);
			return 0;
		case 'V':
			printf("bosto-driver %s\n", BOSTO_VERSION);
			return 0;
		default:
			usage(stderr);
			return 2;
		}
	}

	struct config cfg;
	char default_path[4096];
	config_defaults(&cfg);
	config_default_path(default_path, sizeof(default_path));
	const char *path = opt.config_path;
	if (!path && access(default_path, F_OK) == 0)
		path = default_path;
	if (path) {
		if (config_load(&cfg, path) < 0)
			return 1;
		log_debug("loaded config %s", path);
	}
	config_finalize(&cfg);
	if (print_config) {
		config_print(&cfg, stdout);
		return 0;
	}

	sigset_t mask;
	sigemptyset(&mask);
	sigaddset(&mask, SIGINT);
	sigaddset(&mask, SIGTERM);
	sigaddset(&mask, SIGHUP);
	sigprocmask(SIG_BLOCK, &mask, NULL);
	struct driver d = { .cfg = &cfg, .opt = &opt, .ctl_fd = -1 };
	d.sig_fd = signalfd(-1, &mask, SFD_CLOEXEC);
	if (d.sig_fd < 0) {
		log_error("signalfd: %s", strerror(errno));
		return 1;
	}
	d.ino_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (d.ino_fd >= 0 && inotify_add_watch(d.ino_fd, "/dev", IN_CREATE | IN_ATTRIB) < 0) {
		close(d.ino_fd);
		d.ino_fd = -1;
	}

	const char *err;
	display_state_path(d.state_path, sizeof(d.state_path));
	if (display_load(d.state_path, &d.display, &err) < 0)
		log_error("ignoring %s: %s", d.state_path, err);
	if (d.display.name[0]) {
		char what[DISPLAY_TEXT_MAX + 96];
		describe_display(&d.display, what, sizeof(what));
		log_info("pen covers %s", what);
	}
	if (control_socket_path(d.ctl_path, sizeof(d.ctl_path)) < 0)
		log_info("XDG_RUNTIME_DIR is not set, so bosto-display cannot reach the driver");
	else if ((d.ctl_fd = control_listen(d.ctl_path)) < 0)
		log_error("control socket %s: %s; bosto-display cannot reach the driver", d.ctl_path,
			  errno == EADDRINUSE ? "another bosto-driver is using it" : strerror(errno));

	int status = 0;
	enum tablet_open_result last = TABLET_OK;
	for (;;) {
		struct tablet tab;
		enum tablet_open_result r = tablet_open(&tab);

		if (r == TABLET_OK) {
			enum session_end end = run_session(&tab, &d);
			tablet_close(&tab);
			if (end == END_FATAL)
				status = 1;
			if (end != END_UNPLUGGED || opt.once)
				break;
			last = TABLET_OK;
			continue;
		}

		if (r != last) {
			if (r == TABLET_NO_ACCESS)
				log_error("tablet found, but its /dev/hidraw nodes are not accessible; "
					  "install the udev rule (see README) or replug the tablet");
			else
				log_info("waiting for the tablet (%04x:%04x) to be plugged in", TABLET_VID,
					 TABLET_PID);
			last = r;
		}
		if (opt.once && r == TABLET_NOT_FOUND) {
			status = 1;
			break;
		}
		if (wait_for_device(&d, 3000))
			break;
	}

	if (d.ctl_fd >= 0) {
		close(d.ctl_fd);
		unlink(d.ctl_path);
	}
	if (d.ino_fd >= 0)
		close(d.ino_fd);
	close(d.sig_fd);
	return status;
}

/*
 * bosto-display: chooses which display the Bosto tablet's pen covers.
 *
 * Without options it opens a window showing the displays as they are
 * arranged. Clicking one (or pressing its number) confines the pen to it;
 * "All displays" (or 0) spreads the pen over the whole desktop again.
 * --install-shortcut binds the window to a GNOME keyboard shortcut.
 *
 * bosto-driver does the mapping but cannot see the monitor layout, so this
 * program tells it where the chosen display is. With --background (the
 * bosto-display user service) it also keeps that right when displays are
 * plugged in, unplugged or rearranged. Only one instance runs at a time:
 * later invocations hand their command line to it, so the shortcut opens
 * the window instantly from the background instance.
 */
#include <errno.h>
#include <gtk/gtk.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "control.h"
#include "display.h"
#include "version.h"

#define APP_ID           "io.github.bosto_driver.Display"
#define DEFAULT_SHORTCUT "<Super><Alt>t"
#define SHORTCUT_NAME    "Tablet display"

#define MEDIA_KEYS_SCHEMA "org.gnome.settings-daemon.plugins.media-keys"
#define CUSTOM_SCHEMA     MEDIA_KEYS_SCHEMA ".custom-keybinding"
#define CUSTOM_DIR        "/org/gnome/settings-daemon/plugins/media-keys/custom-keybindings/"

#define PREVIEW_W         520 /* largest size of the arrangement preview, px */
#define PREVIEW_H         240
#define TILE_GAP          8
#define RESYNC_DELAY_MS   400 /* let a display change settle before reading it */
#define DRIVER_TIMEOUT_MS 1000

struct monitor {
	char name[DISPLAY_NAME_MAX]; /* connector, e.g. "DP-2" */
	char *label;                 /* e.g. "BenQ Corporation 24\"" */
	int x, y, w, h;              /* from the desktop's top-left */
};

/* The displays, numbered left to right as in the window and --list. */
struct layout {
	struct monitor *mon;
	int n;
	int desk_w, desk_h;
};

static struct {
	GtkApplication *gtk;
	bool background;            /* follow display changes until the session ends */
	guint resync;               /* pending resync timer, or 0 */
	GFileMonitor *driver_watch; /* notices the driver (re)starting */
	GtkWidget *window;          /* the picker, while open */
	struct layout layout;       /* what the picker shows */
} app;

static int by_position(const void *a, const void *b)
{
	const struct monitor *p = a, *q = b;

	if (p->x != q->x)
		return p->x < q->x ? -1 : 1;
	if (p->y != q->y)
		return p->y < q->y ? -1 : 1;
	return strcmp(p->name, q->name);
}

/* The driver's text format separates fields with spaces, so names have none. */
static void copy_name(char *dst, const char *src, unsigned index)
{
	size_t i = 0;

	if (!src || !*src) {
		snprintf(dst, DISPLAY_NAME_MAX, "display-%u", index + 1);
		return;
	}
	for (; src[i] && i < DISPLAY_NAME_MAX - 1; i++)
		dst[i] = g_ascii_isgraph(src[i]) ? src[i] : '_';
	dst[i] = '\0';
}

static void layout_read(struct layout *l)
{
	GListModel *list = gdk_display_get_monitors(gdk_display_get_default());
	guint count = g_list_model_get_n_items(list);
	int x0 = INT_MAX, y0 = INT_MAX, x1 = INT_MIN, y1 = INT_MIN;

	memset(l, 0, sizeof(*l));
	l->mon = g_new0(struct monitor, count + 1);
	for (guint i = 0; i < count; i++) {
		GdkMonitor *gm = g_list_model_get_item(list, i);
		GdkRectangle r;
		bool mirror = false;

		gdk_monitor_get_geometry(gm, &r);
		for (int j = 0; j < l->n; j++) /* mirrored displays share one area: list it once */
			mirror |= l->mon[j].x == r.x && l->mon[j].y == r.y && l->mon[j].w == r.width &&
				  l->mon[j].h == r.height;
		if (r.width > 0 && r.height > 0 && !mirror) {
			struct monitor *m = &l->mon[l->n++];
			const char *label = gdk_monitor_get_description(gm);
			if (!label)
				label = gdk_monitor_get_model(gm);
			copy_name(m->name, gdk_monitor_get_connector(gm), i);
			m->label = g_strdup(label ? label : m->name);
			m->x = r.x;
			m->y = r.y;
			m->w = r.width;
			m->h = r.height;
			x0 = MIN(x0, r.x);
			y0 = MIN(y0, r.y);
			x1 = MAX(x1, r.x + r.width);
			y1 = MAX(y1, r.y + r.height);
		}
		g_object_unref(gm);
	}
	for (int i = 0; i < l->n; i++) {
		l->mon[i].x -= x0;
		l->mon[i].y -= y0;
	}
	if (l->n > 0) {
		l->desk_w = x1 - x0;
		l->desk_h = y1 - y0;
	}
	qsort(l->mon, (size_t)l->n, sizeof(*l->mon), by_position);
}

static void layout_free(struct layout *l)
{
	for (int i = 0; i < l->n; i++)
		g_free(l->mon[i].label);
	g_free(l->mon);
	memset(l, 0, sizeof(*l));
}

static int layout_find(const struct layout *l, const char *name)
{
	for (int i = 0; i < l->n; i++)
		if (g_ascii_strcasecmp(l->mon[i].name, name) == 0)
			return i;
	return -1;
}

static void layout_target(const struct layout *l, int i, struct display_target *t)
{
	const struct monitor *m = &l->mon[i];

	memset(t, 0, sizeof(*t));
	g_strlcpy(t->name, m->name, sizeof(t->name));
	t->placed = true;
	t->x = m->x;
	t->y = m->y;
	t->w = m->w;
	t->h = m->h;
	t->desk_w = l->desk_w;
	t->desk_h = l->desk_h;
}

/* Sends one request; on success *now is the driver's mapping afterwards. */
static bool driver_call(const char *request, struct display_target *now, char **error)
{
	char path[256], reply[CONTROL_MSG_MAX];
	const char *bad = "";

	if (control_socket_path(path, sizeof(path)) < 0) {
		*error = g_strdup("XDG_RUNTIME_DIR is not set, so the tablet driver cannot be reached.");
		return false;
	}
	if (control_request(path, request, reply, sizeof(reply), DRIVER_TIMEOUT_MS) < 0) {
		if (errno == ENOENT || errno == ECONNREFUSED)
			*error = g_strdup("The tablet driver (bosto-driver) is not running.");
		else
			*error = g_strdup_printf("Cannot reach the tablet driver: %s.", g_strerror(errno));
		return false;
	}
	if (g_str_has_prefix(reply, "error ")) {
		*error = g_strdup_printf("The tablet driver refused: %s.", reply + 6);
		return false;
	}
	if (!g_str_has_prefix(reply, "ok ") || !display_parse(reply + 3, now, &bad)) {
		*error = g_strdup_printf("Unexpected reply from the tablet driver: %s", reply);
		return false;
	}
	return true;
}

static bool driver_set(const struct display_target *t, struct display_target *now, char **error)
{
	char text[DISPLAY_TEXT_MAX], request[CONTROL_MSG_MAX];

	display_format(t, text, sizeof(text));
	snprintf(request, sizeof(request), "set %s", text);
	return driver_call(request, now, error);
}

/*
 * Reads the driver's mapping and brings it up to date with where its display
 * is now: it may have moved, been unplugged (the pen then covers all
 * displays until it is back), or come back.
 */
static bool driver_sync(const struct layout *l, struct display_target *now, char **error)
{
	struct display_target want = { 0 };

	if (!driver_call("get", now, error))
		return false;
	if (!now->name[0] || l->n == 0) /* no layout, e.g. in the middle of a change */
		return true;
	int i = layout_find(l, now->name);
	if (i >= 0)
		layout_target(l, i, &want);
	else
		g_strlcpy(want.name, now->name, sizeof(want.name));
	if (display_equal(&want, now))
		return true;
	return driver_set(&want, now, error);
}

/* ---- The picker window ---- */

static void picker_fill(const char *error);

/* index: a display in app.layout, or -1 for all displays. */
static void choose(int index)
{
	struct display_target t = { 0 }, now;
	g_autofree char *error = NULL;

	if (index >= 0)
		layout_target(&app.layout, index, &t);
	if (driver_set(&t, &now, &error))
		gtk_window_destroy(GTK_WINDOW(app.window));
	else
		picker_fill(error);
}

static void on_tile(GtkButton *button, gpointer number)
{
	(void)button;
	choose(GPOINTER_TO_INT(number) - 1);
}

static GtkWidget *label_new(const char *text, const char *css_class)
{
	GtkWidget *l = gtk_label_new(text);

	gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
	if (css_class)
		gtk_widget_add_css_class(l, css_class);
	return l;
}

/* A button with an optional big number over a title and a caption. */
static GtkWidget *tile_new(const char *number, const char *title, const char *caption,
			   bool current)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	GtkWidget *button = gtk_button_new();

	gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
	if (number)
		gtk_box_append(GTK_BOX(box), label_new(number, "bosto-number"));
	gtk_box_append(GTK_BOX(box), label_new(title, "bosto-title"));
	GtkWidget *cap = label_new(caption, "bosto-caption");
	if (!current)
		gtk_widget_add_css_class(cap, "dim-label");
	gtk_box_append(GTK_BOX(box), cap);

	gtk_button_set_child(GTK_BUTTON(button), box);
	gtk_widget_add_css_class(button, "bosto-tile");
	if (current)
		gtk_widget_add_css_class(button, "suggested-action");
	return button;
}

static int scaled(int v, double scale)
{
	return (int)(v * scale + 0.5);
}

/* (Re)builds the window's contents from the current layout and mapping. */
static void picker_fill(const char *error)
{
	struct display_target now = { 0 };
	g_autofree char *sync_error = NULL;
	const struct layout *l = &app.layout;
	GtkWidget *focus = NULL;
	char text[DISPLAY_NAME_MAX + 128];

	layout_free(&app.layout);
	layout_read(&app.layout);
	bool ok = driver_sync(l, &now, &sync_error);
	if (!error)
		error = sync_error;

	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_widget_set_margin_top(box, 18);
	gtk_widget_set_margin_bottom(box, 18);
	gtk_widget_set_margin_start(box, 18);
	gtk_widget_set_margin_end(box, 18);

	GtkWidget *heading = gtk_label_new("Choose the display the tablet's pen covers");
	gtk_widget_add_css_class(heading, "bosto-heading");
	gtk_label_set_xalign(GTK_LABEL(heading), 0);
	gtk_box_append(GTK_BOX(box), heading);

	if (l->n > 0) {
		double scale = MIN((double)PREVIEW_W / l->desk_w, (double)PREVIEW_H / l->desk_h);
		GtkWidget *fixed = gtk_fixed_new();
		gtk_widget_set_halign(fixed, GTK_ALIGN_CENTER);
		gtk_widget_set_size_request(fixed, scaled(l->desk_w, scale), scaled(l->desk_h, scale));
		for (int i = 0; i < l->n; i++) {
			const struct monitor *m = &l->mon[i];
			bool current = ok && now.placed && strcmp(now.name, m->name) == 0;
			int x0 = scaled(m->x, scale), y0 = scaled(m->y, scale);
			int x1 = scaled(m->x + m->w, scale), y1 = scaled(m->y + m->h, scale);
			char number[16];

			snprintf(number, sizeof(number), "%d", i + 1);
			snprintf(text, sizeof(text), "%s · %d × %d%s", m->name, m->w, m->h,
				 current ? " · current" : "");
			GtkWidget *tile = tile_new(number, m->label, text, current);
			gtk_widget_set_size_request(tile, MAX(x1 - x0 - TILE_GAP, 1),
						    MAX(y1 - y0 - TILE_GAP, 1));
			gtk_fixed_put(GTK_FIXED(fixed), tile, x0 + TILE_GAP / 2, y0 + TILE_GAP / 2);
			g_signal_connect(tile, "clicked", G_CALLBACK(on_tile), GINT_TO_POINTER(i + 1));
			if (current)
				focus = tile;
		}
		gtk_box_append(GTK_BOX(box), fixed);
	}

	bool all_current = ok && !now.placed;
	snprintf(text, sizeof(text), "The whole %d × %d desktop%s", l->desk_w, l->desk_h,
		 all_current ? " · current" : "");
	GtkWidget *all = tile_new(NULL, "All displays", text, all_current);
	g_signal_connect(all, "clicked", G_CALLBACK(on_tile), GINT_TO_POINTER(0));
	gtk_box_append(GTK_BOX(box), all);
	if (!focus)
		focus = all;

	g_autofree char *note = NULL;
	if (error)
		note = g_strdup(error);
	else if (now.name[0] && !now.placed)
		note = g_strdup_printf("%s is not connected, so the pen covers all displays until "
				       "it is back.",
				       now.name);
	if (note) {
		GtkWidget *msg = gtk_label_new(note);
		gtk_label_set_wrap(GTK_LABEL(msg), TRUE);
		gtk_label_set_xalign(GTK_LABEL(msg), 0);
		if (error)
			gtk_widget_add_css_class(msg, "bosto-error");
		gtk_box_append(GTK_BOX(box), msg);
	}

	if (l->n > 1)
		snprintf(text, sizeof(text), "Press 1–%d for a display, 0 for all, Esc to close.",
			 l->n);
	else
		snprintf(text, sizeof(text), "Press 1 for the display, 0 for all, Esc to close.");
	GtkWidget *hint = gtk_label_new(text);
	gtk_widget_add_css_class(hint, "dim-label");
	gtk_widget_add_css_class(hint, "bosto-caption");
	gtk_box_append(GTK_BOX(box), hint);

	gtk_window_set_child(GTK_WINDOW(app.window), box);
	gtk_window_set_focus(GTK_WINDOW(app.window), focus);
}

static gboolean on_key(GtkEventControllerKey *controller, guint keyval, guint keycode,
		       GdkModifierType state, gpointer data)
{
	int digit = -1;

	(void)controller, (void)keycode, (void)data;
	if (state & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK))
		return FALSE;
	if (keyval == GDK_KEY_Escape) {
		gtk_window_destroy(GTK_WINDOW(app.window));
		return TRUE;
	}
	if (keyval >= GDK_KEY_0 && keyval <= GDK_KEY_9)
		digit = (int)(keyval - GDK_KEY_0);
	else if (keyval >= GDK_KEY_KP_0 && keyval <= GDK_KEY_KP_9)
		digit = (int)(keyval - GDK_KEY_KP_0);
	else if (keyval == GDK_KEY_a || keyval == GDK_KEY_A)
		digit = 0;
	if (digit < 0 || digit > app.layout.n)
		return FALSE;
	choose(digit - 1);
	return TRUE;
}

static void on_window_destroy(GtkWidget *window, gpointer data)
{
	(void)window, (void)data;
	app.window = NULL;
	layout_free(&app.layout);
}

static void show_picker(void)
{
	if (app.window) {
		gtk_window_present(GTK_WINDOW(app.window));
		return;
	}
	app.window = gtk_window_new();
	gtk_window_set_application(GTK_WINDOW(app.window), app.gtk);
	gtk_window_set_title(GTK_WINDOW(app.window), "Tablet Display");
	gtk_window_set_icon_name(GTK_WINDOW(app.window), "input-tablet");
	gtk_window_set_resizable(GTK_WINDOW(app.window), FALSE);

	GtkEventController *keys = gtk_event_controller_key_new();
	gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
	g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key), NULL);
	gtk_widget_add_controller(app.window, keys);
	g_signal_connect(app.window, "destroy", G_CALLBACK(on_window_destroy), NULL);

	picker_fill(NULL);
	gtk_window_present(GTK_WINDOW(app.window));
}

/* ---- Following display changes ---- */

static gboolean resync(gpointer data)
{
	(void)data;
	app.resync = 0;
	if (app.window) {
		picker_fill(NULL); /* syncs too */
	} else {
		struct layout l;
		struct display_target now;
		g_autofree char *error = NULL;

		layout_read(&l);
		if (!driver_sync(&l, &now, &error))
			g_debug("%s", error);
		layout_free(&l);
	}
	return G_SOURCE_REMOVE;
}

static void schedule_resync(void)
{
	if (app.resync)
		g_source_remove(app.resync);
	app.resync = g_timeout_add(RESYNC_DELAY_MS, resync, NULL);
}

static void on_geometry(GObject *monitor, GParamSpec *pspec, gpointer data)
{
	(void)monitor, (void)pspec, (void)data;
	schedule_resync();
}

static void watch_monitors(GListModel *list)
{
	for (guint i = 0; i < g_list_model_get_n_items(list); i++) {
		GdkMonitor *m = g_list_model_get_item(list, i);
		if (!g_object_get_data(G_OBJECT(m), "bosto-watched")) {
			g_signal_connect(m, "notify::geometry", G_CALLBACK(on_geometry), NULL);
			g_object_set_data(G_OBJECT(m), "bosto-watched", GINT_TO_POINTER(1));
		}
		g_object_unref(m);
	}
}

static void on_monitors_changed(GListModel *list, guint position, guint removed, guint added,
				gpointer data)
{
	(void)position, (void)removed, (void)added, (void)data;
	watch_monitors(list);
	schedule_resync();
}

static void on_driver_socket(GFileMonitor *monitor, GFile *file, GFile *other,
			     GFileMonitorEvent event, gpointer data)
{
	(void)monitor, (void)file, (void)other, (void)data;
	if (event == G_FILE_MONITOR_EVENT_CREATED) /* the driver (re)started */
		schedule_resync();
}

static void start_background(void)
{
	char path[256];

	if (app.background)
		return;
	app.background = true;
	g_application_hold(G_APPLICATION(app.gtk));
	if (control_socket_path(path, sizeof(path)) == 0) {
		GFile *file = g_file_new_for_path(path);
		app.driver_watch = g_file_monitor_file(file, G_FILE_MONITOR_NONE, NULL, NULL);
		if (app.driver_watch)
			g_signal_connect(app.driver_watch, "changed", G_CALLBACK(on_driver_socket),
					 NULL);
		g_object_unref(file);
	}
	schedule_resync();
}

/* ---- Command line ---- */

static void print_layout(GApplicationCommandLine *cl, const struct layout *l,
			 const struct display_target *now, bool ok)
{
	char at[32];

	for (int i = 0; i < l->n; i++) {
		const struct monitor *m = &l->mon[i];
		bool current = ok && now->placed && strcmp(now->name, m->name) == 0;
		snprintf(at, sizeof(at), "at %d,%d", m->x, m->y);
		g_application_command_line_print(cl, "%c %d  %-10s %5d x %-5d %-14s %s\n",
						 current ? '*' : ' ', i + 1, m->name, m->w, m->h, at,
						 m->label);
	}
	g_application_command_line_print(cl, "%c 0  %-10s %5d x %-5d %-14s %s\n",
					 ok && !now->placed ? '*' : ' ', "all", l->desk_w,
					 l->desk_h, "", "All displays");
}

static int cmd_list(GApplicationCommandLine *cl)
{
	struct layout l;
	struct display_target now = { 0 };
	g_autofree char *error = NULL;

	layout_read(&l);
	bool ok = driver_sync(&l, &now, &error);
	print_layout(cl, &l, &now, ok);
	if (!ok)
		g_application_command_line_printerr(cl, "%s\n", error);
	else if (now.name[0] && !now.placed)
		g_application_command_line_print(cl,
						 "%s is chosen but not connected, so the pen "
						 "covers all displays until it is back.\n",
						 now.name);
	layout_free(&l);
	return ok ? 0 : 1;
}

static int cmd_select(GApplicationCommandLine *cl, const char *which)
{
	struct layout l;
	struct display_target t = { 0 }, now = { 0 };
	g_autofree char *error = NULL;
	int status = 0;

	layout_read(&l);
	if (g_ascii_strcasecmp(which, "all") != 0 && strcmp(which, "0") != 0) {
		char *end;
		long k = strtol(which, &end, 10);
		int i = *which && *end == '\0' ? (k >= 1 && k <= l.n ? (int)k - 1 : -1)
					       : layout_find(&l, which);
		if (i < 0) {
			g_application_command_line_printerr(cl, "There is no display '%s'. These are:\n",
							    which);
			print_layout(cl, &l, &now, false);
			status = 2;
			goto out;
		}
		layout_target(&l, i, &t);
	}
	if (!driver_set(&t, &now, &error)) {
		g_application_command_line_printerr(cl, "%s\n", error);
		status = 1;
	} else if (t.name[0]) {
		g_application_command_line_print(cl, "The pen now covers %s (%d x %d at %d,%d).\n",
						 t.name, t.w, t.h, t.x, t.y);
	} else {
		g_application_command_line_print(cl, "The pen now covers all displays.\n");
	}
out:
	layout_free(&l);
	return status;
}

/* ---- GNOME keyboard shortcut ---- */

/* GSettings for a schema, or NULL if it is not installed (g_settings_new would abort). */
static GSettings *settings_new(const char *schema_id, const char *path)
{
	GSettingsSchemaSource *source = g_settings_schema_source_get_default();
	GSettingsSchema *schema =
		source ? g_settings_schema_source_lookup(source, schema_id, TRUE) : NULL;

	if (!schema)
		return NULL;
	GSettings *s = g_settings_new_full(schema, NULL, path);
	g_settings_schema_unref(schema);
	return s;
}

/* Does this custom shortcut run bosto-display? */
static bool is_ours(GSettings *entry)
{
	g_autofree char *command = g_settings_get_string(entry, "command");
	g_auto(GStrv) argv = NULL;

	if (!g_shell_parse_argv(command, NULL, &argv, NULL))
		return false;
	g_autofree char *base = g_path_get_basename(argv[0]);
	return strcmp(base, "bosto-display") == 0;
}

static bool same_accel(const char *accel, guint key, GdkModifierType mods)
{
	guint k;
	GdkModifierType m;

	return gtk_accelerator_parse(accel, &k, &m) && k != 0 && gdk_keyval_to_lower(k) == key &&
	       m == mods;
}

static char *conflict_in_schema(const char *schema_id, guint key, GdkModifierType mods)
{
	GSettingsSchemaSource *source = g_settings_schema_source_get_default();
	GSettingsSchema *schema =
		source ? g_settings_schema_source_lookup(source, schema_id, TRUE) : NULL;
	char *found = NULL;

	if (!schema)
		return NULL;
	GSettings *settings = g_settings_new_full(schema, NULL, NULL);
	g_auto(GStrv) keys = g_settings_schema_list_keys(schema);
	for (int i = 0; keys[i] && !found; i++) {
		GVariant *v = g_settings_get_value(settings, keys[i]);
		bool hit = false;
		if (g_variant_is_of_type(v, G_VARIANT_TYPE_STRING_ARRAY)) {
			g_autofree const char **list = g_variant_get_strv(v, NULL);
			for (int j = 0; list[j] && !hit; j++)
				hit = same_accel(list[j], key, mods);
		} else if (g_variant_is_of_type(v, G_VARIANT_TYPE_STRING)) {
			hit = same_accel(g_variant_get_string(v, NULL), key, mods);
		}
		if (hit) {
			GSettingsSchemaKey *sk = g_settings_schema_get_key(schema, keys[i]);
			const char *summary = g_settings_schema_key_get_summary(sk);
			found = g_strdup_printf("\"%s\"", summary ? summary : keys[i]);
			g_settings_schema_key_unref(sk);
		}
		g_variant_unref(v);
	}
	g_object_unref(settings);
	g_settings_schema_unref(schema);
	return found;
}

/* Describes another shortcut already using these keys, or returns NULL. */
static char *find_conflict(GSettings *media, guint key, GdkModifierType mods, const char *own)
{
	static const char *const schemas[] = {
		"org.gnome.desktop.wm.keybindings",     "org.gnome.shell.keybindings",
		"org.gnome.mutter.keybindings",         "org.gnome.mutter.wayland.keybindings",
		MEDIA_KEYS_SCHEMA,
	};
	char *found = NULL;

	for (size_t s = 0; s < G_N_ELEMENTS(schemas) && !found; s++)
		found = conflict_in_schema(schemas[s], key, mods);

	g_auto(GStrv) paths = g_settings_get_strv(media, "custom-keybindings");
	for (int i = 0; paths[i] && !found; i++) {
		if (strcmp(paths[i], own) == 0)
			continue;
		g_autoptr(GSettings) entry = settings_new(CUSTOM_SCHEMA, paths[i]);
		if (!entry)
			continue;
		g_autofree char *binding = g_settings_get_string(entry, "binding");
		if (same_accel(binding, key, mods)) {
			g_autofree char *name = g_settings_get_string(entry, "name");
			found = g_strdup_printf("the custom shortcut \"%s\"", name);
		}
	}
	return found;
}

static int cmd_install_shortcut(GApplicationCommandLine *cl, const char *accel)
{
	guint key;
	GdkModifierType mods;
	g_autofree char *exe = g_file_read_link("/proc/self/exe", NULL);
	g_autofree char *command = g_shell_quote(exe ? exe : "bosto-display");

	if (!gtk_accelerator_parse(accel, &key, &mods) || key == 0) {
		g_application_command_line_printerr(cl, "'%s' is not a valid shortcut; write it like '%s'.\n",
						    accel, DEFAULT_SHORTCUT);
		return 2;
	}
	key = gdk_keyval_to_lower(key);
	g_autoptr(GSettings) media = settings_new(MEDIA_KEYS_SCHEMA, NULL);
	if (!media) {
		g_application_command_line_printerr(
			cl,
			"GNOME's custom keyboard shortcuts are not available here. Bind this command\n"
			"to a key in your desktop's keyboard settings instead:\n  %s\n",
			command);
		return 1;
	}

	/* Reuse our existing entry, or take the first free customN slot. */
	g_auto(GStrv) paths = g_settings_get_strv(media, "custom-keybindings");
	g_autofree char *path = NULL;
	for (int i = 0; paths[i] && !path; i++) {
		g_autoptr(GSettings) entry = settings_new(CUSTOM_SCHEMA, paths[i]);
		if (entry && is_ours(entry))
			path = g_strdup(paths[i]);
	}
	bool added = !path;
	for (int n = 0; !path; n++) {
		g_autofree char *candidate = g_strdup_printf(CUSTOM_DIR "custom%d/", n);
		if (!g_strv_contains((const char *const *)paths, candidate))
			path = g_steal_pointer(&candidate);
	}

	g_autoptr(GSettings) entry = settings_new(CUSTOM_SCHEMA, path);
	if (!entry) {
		g_application_command_line_printerr(cl, "GNOME's custom shortcut schema is missing.\n");
		return 1;
	}
	g_autofree char *label = gtk_accelerator_get_label(key, mods);
	g_autofree char *conflict = find_conflict(media, key, mods, path);
	if (conflict) { /* GNOME would run only one of them */
		g_application_command_line_printerr(
			cl,
			"%s is already used by %s. Pick other keys, for example\n"
			"  --install-shortcut='<Super><Alt>d'\n",
			label, conflict);
		return 1;
	}
	g_autofree char *binding = gtk_accelerator_name(key, mods);
	g_settings_set_string(entry, "name", SHORTCUT_NAME);
	g_settings_set_string(entry, "command", command);
	g_settings_set_string(entry, "binding", binding);
	if (added) {
		GStrvBuilder *builder = g_strv_builder_new();
		g_strv_builder_addv(builder, (const char **)paths);
		g_strv_builder_add(builder, path);
		g_auto(GStrv) list = g_strv_builder_end(builder);
		g_strv_builder_unref(builder);
		g_settings_set_strv(media, "custom-keybindings", (const char *const *)list);
	}
	g_settings_sync();
	g_application_command_line_print(cl, "%s now opens the display picker (%s).\n", label,
					 command);
	return 0;
}

static int cmd_remove_shortcut(GApplicationCommandLine *cl)
{
	g_autoptr(GSettings) media = settings_new(MEDIA_KEYS_SCHEMA, NULL);
	int removed = 0;

	if (!media) {
		g_application_command_line_printerr(cl, "GNOME's custom keyboard shortcuts are not "
							"available here.\n");
		return 1;
	}
	g_auto(GStrv) paths = g_settings_get_strv(media, "custom-keybindings");
	GStrvBuilder *keep = g_strv_builder_new();
	for (int i = 0; paths[i]; i++) {
		g_autoptr(GSettings) entry = settings_new(CUSTOM_SCHEMA, paths[i]);
		if (entry && is_ours(entry)) {
			g_settings_reset(entry, "name");
			g_settings_reset(entry, "command");
			g_settings_reset(entry, "binding");
			removed++;
		} else {
			g_strv_builder_add(keep, paths[i]);
		}
	}
	g_auto(GStrv) list = g_strv_builder_end(keep);
	g_strv_builder_unref(keep);
	if (removed) {
		g_settings_set_strv(media, "custom-keybindings", (const char *const *)list);
		g_settings_sync();
		g_application_command_line_print(cl, "Removed the display picker's shortcut.\n");
	} else {
		g_application_command_line_print(cl, "There was no display picker shortcut.\n");
	}
	return 0;
}

/* ---- Application ---- */

static const GOptionEntry options[] = {
	{ "list", 'l', 0, G_OPTION_ARG_NONE, NULL,
	  "List the displays; * marks the one the pen covers", NULL },
	{ "select", 's', 0, G_OPTION_ARG_STRING, NULL,
	  "Make the pen cover a display: its number from --list, its name (e.g. DP-2), or all",
	  "DISPLAY" },
	{ "background", 0, 0, G_OPTION_ARG_NONE, NULL,
	  "Keep running and keep the pen on its display when displays change", NULL },
	{ "install-shortcut", 0, 0, G_OPTION_ARG_STRING, NULL,
	  "Add a GNOME keyboard shortcut that opens this window (default " DEFAULT_SHORTCUT ")",
	  "KEYS" },
	{ "remove-shortcut", 0, 0, G_OPTION_ARG_NONE, NULL, "Remove that shortcut", NULL },
	{ "version", 'V', 0, G_OPTION_ARG_NONE, NULL, "Print the version", NULL },
	{ NULL, 0, 0, 0, NULL, NULL, NULL },
};

static int on_command_line(GApplication *gapp, GApplicationCommandLine *cl, gpointer data)
{
	GVariantDict *opts = g_application_command_line_get_options_dict(cl);
	const char *select = NULL, *shortcut = NULL;
	gboolean list = FALSE, background = FALSE, remove = FALSE;
	int argc;
	g_auto(GStrv) argv = g_application_command_line_get_arguments(cl, &argc);

	(void)gapp, (void)data;
	g_variant_dict_lookup(opts, "list", "b", &list);
	g_variant_dict_lookup(opts, "select", "&s", &select);
	g_variant_dict_lookup(opts, "background", "b", &background);
	g_variant_dict_lookup(opts, "install-shortcut", "&s", &shortcut);
	g_variant_dict_lookup(opts, "remove-shortcut", "b", &remove);
	if (argc > 1) {
		g_application_command_line_printerr(cl, "Unexpected argument '%s' (see --help).\n",
						    argv[1]);
		return 2;
	}
	if (shortcut)
		return cmd_install_shortcut(cl, shortcut);
	if (remove)
		return cmd_remove_shortcut(cl);
	if (list)
		return cmd_list(cl);
	if (select)
		return cmd_select(cl, select);
	if (background)
		start_background();
	else
		show_picker();
	return 0;
}

/* Answered by the invoking process, without starting or contacting the app. */
static int on_local_options(GApplication *gapp, GVariantDict *opts, gpointer data)
{
	(void)gapp, (void)data;
	if (g_variant_dict_contains(opts, "version")) {
		g_print("bosto-display %s\n", BOSTO_VERSION);
		return 0;
	}
	return -1;
}

static void on_startup(GApplication *gapp, gpointer data)
{
	static const char css[] = ".bosto-heading { font-weight: bold; }\n"
				  ".bosto-tile { padding: 8px 10px; }\n"
				  ".bosto-number { font-size: 28px; font-weight: 800; }\n"
				  ".bosto-caption { font-size: 12px; }\n"
				  ".bosto-error { color: @error_color; }\n";
	GtkCssProvider *provider = gtk_css_provider_new();
	GListModel *monitors = gdk_display_get_monitors(gdk_display_get_default());

	(void)gapp, (void)data;
	gtk_css_provider_load_from_string(provider, css);
	gtk_style_context_add_provider_for_display(gdk_display_get_default(),
						   GTK_STYLE_PROVIDER(provider),
						   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(provider);
	watch_monitors(monitors);
	g_signal_connect(monitors, "items-changed", G_CALLBACK(on_monitors_changed), NULL);
}

int main(int argc, char **argv)
{
	/* A bare --install-shortcut means the default keys. */
	for (int i = 1; i < argc; i++)
		if (strcmp(argv[i], "--install-shortcut") == 0 &&
		    (i + 1 == argc || argv[i + 1][0] == '-'))
			argv[i] = (char *)"--install-shortcut=" DEFAULT_SHORTCUT;

	app.gtk = gtk_application_new(APP_ID, G_APPLICATION_HANDLES_COMMAND_LINE);
	g_application_set_option_context_summary(
		G_APPLICATION(app.gtk),
		"Chooses which display the Bosto tablet's pen covers. Without options it opens\n"
		"a window showing the displays; pick one, or all of them.");
	g_application_add_main_option_entries(G_APPLICATION(app.gtk), options);
	g_signal_connect(app.gtk, "handle-local-options", G_CALLBACK(on_local_options), NULL);
	g_signal_connect(app.gtk, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(app.gtk, "command-line", G_CALLBACK(on_command_line), NULL);
	int status = g_application_run(G_APPLICATION(app.gtk), argc, argv);
	g_object_unref(app.gtk);
	return status;
}

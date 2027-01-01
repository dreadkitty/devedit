#define _POSIX_C_SOURCE 200809L

#include <gtk/gtk.h>

#include <string.h>

#include "minimap.h"

static gint failures = 0;

#define CHECK(cond, msg) G_STMT_START { \
    if (!(cond)) { g_printerr("  [FAIL] %s\n", msg); failures++; } \
} G_STMT_END

static void test_line_step(void)
{
    CHECK(minimap_line_step(0, 10) == 1, "empty document steps by 1");
    CHECK(minimap_line_step(5, 10) == 1, "short document steps by 1");
    CHECK(minimap_line_step(100, 10) == 10, "even sampling");
    CHECK(minimap_line_step(101, 10) == 11, "round up sampling");
    CHECK(minimap_line_step(100, 0) == 100, "zero max rows clamps to 1");
    CHECK(minimap_line_step(3, 1) == 3, "single row samples every 3rd");
}

static void test_bar_width(void)
{
    CHECK(minimap_bar_width(0, 200, 58) == 0, "empty line has no bar");
    CHECK(minimap_bar_width(100, 200, 58) == 29, "half length is half width");
    CHECK(minimap_bar_width(200, 200, 58) == 58, "full length fills width");
    CHECK(minimap_bar_width(400, 200, 58) == 58, "overlong line is capped");
    CHECK(minimap_bar_width(1, 200, 58) == 1, "nonempty line keeps 1px");
    CHECK(minimap_bar_width(100, 200, 0) == 0, "zero max width is zero");
}

static void test_line_length_is_bounded(void)
{
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    GString *text = g_string_new("    \n   code\nx");
    for (guint i = 0; i < 5000; i++) g_string_append_c(text, ' ');
    g_string_append_c(text, '\n');
    for (guint i = 0; i < 200; i++) g_string_append_c(text, ' ');
    g_string_append(text, "late\n");
    gtk_text_buffer_set_text(buffer, text->str, (gint)text->len);

    GtkTextIter line;
    gtk_text_buffer_get_iter_at_line(buffer, &line, 0);
    CHECK(minimap_line_length(&line) == 0, "whitespace-only line has no bar");
    gtk_text_buffer_get_iter_at_line(buffer, &line, 1);
    CHECK(minimap_line_length(&line) == 7, "nonempty line width is sampled");
    gtk_text_buffer_get_iter_at_line(buffer, &line, 2);
    CHECK(minimap_line_length(&line) == 200,
          "long lines are capped at the scan budget");
    gtk_text_buffer_get_iter_at_line(buffer, &line, 3);
    CHECK(minimap_line_length(&line) == 0,
          "content beyond the scan budget does not trigger an unbounded scan");

    g_string_free(text, TRUE);
    g_object_unref(buffer);
}

static void pixel_at(cairo_surface_t *surface, int x, int y,
                     guint8 *b, guint8 *g, guint8 *r, guint8 *a)
{
    guint8 *data = cairo_image_surface_get_data(surface);
    int stride = cairo_image_surface_get_stride(surface);
    guint8 *p = data + y * stride + x * 4;
    *b = p[0]; *g = p[1]; *r = p[2]; *a = p[3];
}

static void test_draw_offscreen(void)
{
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(buffer, "hello world\nfoo\nbar baz qux\n", -1);
    GtkWidget *view = gtk_text_view_new_with_buffer(buffer);
    g_object_ref_sink(view);

    const char *bg = "#2e3436";
    cairo_surface_t *surface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 64, 100);
    cairo_t *cr = cairo_create(surface);
    devedit_minimap_draw(cr, GTK_TEXT_VIEW(view), 64, 100,
                         bg, "#a2a6bc", "#8b9dff", bg);
    cairo_destroy(cr);
    cairo_surface_flush(surface);

    guint8 b, g, r, a;
    pixel_at(surface, 0, 0, &b, &g, &r, &a);
    CHECK(a == 0xff && r == 0x2e && g == 0x34 && b == 0x36,
          "background painted with theme bg");

    gboolean any_bar = FALSE;
    for (int y = 0; y < 100 && !any_bar; y++) {
        for (int x = 0; x < 64; x++) {
            pixel_at(surface, x, y, &b, &g, &r, &a);
            if (!(r == 0x2e && g == 0x34 && b == 0x36)) {
                any_bar = TRUE;
                break;
            }
        }
    }
    CHECK(any_bar, "text lines produce visible bars");

    cr = cairo_create(surface);
    devedit_minimap_draw(cr, NULL, 64, 100, bg, "#a2a6bc", "#8b9dff",
                         "#303440");
    cairo_destroy(cr);
    CHECK(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS,
          "NULL view draw is safe");

    cairo_surface_destroy(surface);
    gtk_widget_destroy(view);
    g_object_unref(view);
    g_object_unref(buffer);
}

static void test_cursor_marker_survives_sampling(void)
{
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    GString *text = g_string_new(NULL);
    for (guint i = 0; i < 32; i++) {
        if (i != 0) g_string_append_c(text, '\n');
        g_string_append(text, "line");
    }
    gtk_text_buffer_set_text(buffer, text->str, (gint)text->len);
    g_string_free(text, TRUE);

    GtkWidget *view = gtk_text_view_new_with_buffer(buffer);
    g_object_ref_sink(view);
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_line(buffer, &cursor, 3);
    gtk_text_buffer_place_cursor(buffer, &cursor);

    cairo_surface_t *surface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 64, 4);
    cairo_t *cr = cairo_create(surface);
    devedit_minimap_draw(cr, GTK_TEXT_VIEW(view), 64, 4,
                         "#000000", "#000000", "#ff0000", "#000000");
    cairo_destroy(cr);
    cairo_surface_flush(surface);

    guint8 b, g, r, a;
    pixel_at(surface, 3, 0, &b, &g, &r, &a);
    CHECK(r > 100 && g < 20 && b < 20 && a == 0xff,
          "cursor line remains highlighted when document lines are sampled");

    cairo_surface_destroy(surface);
    gtk_widget_destroy(view);
    g_object_unref(view);
    g_object_unref(buffer);
}

static void test_weak_view_lifetime(void)
{
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(buffer, "one\ntwo\n", -1);
    GtkWidget *view = gtk_text_view_new_with_buffer(buffer);
    g_object_ref_sink(view);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    g_object_ref_sink(scroll);
    gtk_container_add(GTK_CONTAINER(scroll), view);

    GtkWidget *mm = devedit_minimap_new(GTK_TEXT_VIEW(view));
    g_object_ref_sink(mm);
    GtkAdjustment *vadj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(view));
    guint signal_id = g_signal_lookup("value-changed", GTK_TYPE_ADJUSTMENT);
    gulong handler = vadj != NULL
        ? g_signal_handler_find(vadj, G_SIGNAL_MATCH_ID | G_SIGNAL_MATCH_DATA,
                                signal_id, 0, NULL, NULL, mm) : 0;
    CHECK(handler != 0, "vertical scrolling invalidates the minimap");
    devedit_minimap_set_palette(mm, "#1e1e2e", "#cdd6f4", "#89b4fa",
                                "#313244");

    /* Destroy the view first: the minimap must survive via weak pointer. */
    gtk_widget_destroy(scroll);
    g_object_unref(scroll);
    g_object_unref(view);
    gtk_widget_destroy(mm);
    g_object_unref(mm);
    g_object_unref(buffer);
    CHECK(TRUE, "view destroyed before minimap does not crash");
}

static guint critical_count = 0;

static void count_critical(const gchar *domain, GLogLevelFlags level,
                           const gchar *message, gpointer data)
{
    (void)domain; (void)level; (void)message; (void)data;
    critical_count++;
}

/* Regression test: every minimap signal callback must match its signal's
 * exact parameter list. A callback with fewer parameters than the signal
 * binds user_data to the wrong argument, and queue_draw on the resulting
 * garbage pointer logs GLib criticals (the "invalid uninstantiatable type
 * in cast to GtkWidget" / "gtk_widget_queue_draw assertion" spam). */
static void test_signal_callbacks_log_no_criticals(void)
{
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(buffer, "one\ntwo\nthree\n", -1);
    GtkWidget *view = gtk_text_view_new_with_buffer(buffer);
    g_object_ref_sink(view);
    GtkWidget *mm = devedit_minimap_new(GTK_TEXT_VIEW(view));
    g_object_ref_sink(mm);

    GLogFunc old_handler = g_log_set_default_handler(count_critical, NULL);
    critical_count = 0;

    GtkTextIter iter;
    for (gint line = 0; line < 3; line++) {
        gtk_text_buffer_get_iter_at_line(buffer, &iter, line);
        gtk_text_buffer_place_cursor(buffer, &iter);
    }
    gtk_text_buffer_insert_at_cursor(buffer, "x", -1);
    GtkAdjustment *vadj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(view));
    if (vadj != NULL) gtk_adjustment_set_value(vadj, 1.0);

    g_log_set_default_handler(old_handler, NULL);
    CHECK(critical_count == 0, "minimap signal callbacks log no criticals");

    gtk_widget_destroy(mm);
    g_object_unref(mm);
    gtk_widget_destroy(view);
    g_object_unref(view);
    g_object_unref(buffer);
}

int main(int argc, char **argv)
{
    if (!gtk_init_check(&argc, &argv)) return 77;
    test_line_step();
    test_bar_width();
    test_line_length_is_bounded();
    test_draw_offscreen();
    test_cursor_marker_survives_sampling();
    test_weak_view_lifetime();
    test_signal_callbacks_log_no_criticals();
    if (failures == 0) g_print("minimap: all tests passed\n");
    return failures == 0 ? 0 : 1;
}

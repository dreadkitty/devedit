/* DevEdit minimap: a scaled overview strip beside the editor view.
 * C11, GTK 3. Draws at most one bar per pixel row, scanning at most
 * MINIMAP_SCAN_CHARS characters per sampled line, so even very large
 * documents cost bounded work per redraw. */

#include "minimap.h"

#define MINIMAP_WIDTH       64
#define MINIMAP_SCAN_CHARS  200u
#define MINIMAP_BAR_X       3.0

/* Characters of leading whitespace do not produce visible bars; a line
 * is "empty" for minimap purposes when it has no non-whitespace glyph. */

guint minimap_line_step(guint n_lines, guint max_rows)
{
    if (max_rows == 0) max_rows = 1;
    if (n_lines <= max_rows) return 1;
    return (n_lines + max_rows - 1) / max_rows;
}

guint minimap_bar_width(guint line_len, guint max_len, guint max_width)
{
    if (max_width == 0 || line_len == 0) return 0;
    if (max_len == 0) max_len = 1;
    if (line_len > max_len) line_len = max_len;
    guint w = (guint)(((guint64)line_len * max_width) / max_len);
    if (w == 0) w = 1;
    if (w > max_width) w = max_width;
    return w;
}

typedef struct {
    GtkTextView *view; /* weak */
    char *bg, *bar, *current, *viewport;
} Minimap;

static void minimap_free(Minimap *mm)
{
    if (mm->view != NULL)
        g_object_remove_weak_pointer(G_OBJECT(mm->view), (gpointer *)&mm->view);
    g_free(mm->bg);
    g_free(mm->bar);
    g_free(mm->current);
    g_free(mm->viewport);
    g_free(mm);
}

static void minimap_queue(GtkWidget *area)
{
    gtk_widget_queue_draw(area);
}

/* Each callback matches its signal's exact parameter list: GTK passes
 * user_data last, so a callback with fewer parameters than the signal
 * would bind user_data to the wrong argument. */
static void minimap_on_buffer_changed(GtkTextBuffer *buffer, gpointer data)
{
    (void)buffer;
    minimap_queue(GTK_WIDGET(data));
}

static void minimap_on_mark_set(GtkTextBuffer *buffer,
                                const GtkTextIter *location,
                                GtkTextMark *mark, gpointer data)
{
    (void)buffer; (void)location; (void)mark;
    minimap_queue(GTK_WIDGET(data));
}

static void minimap_on_vadjustment(GtkAdjustment *adj, gpointer data)
{
    (void)adj;
    minimap_queue(GTK_WIDGET(data));
}

/* Approximate line width from a bounded prefix. Whitespace-only prefixes
 * are treated as blank so a pathological long line cannot stall redraws. */
guint minimap_line_length(GtkTextIter *line)
{
    GtkTextIter scan = *line;
    guint len = 0;
    gboolean has_text = FALSE;
    while (len < MINIMAP_SCAN_CHARS && !gtk_text_iter_ends_line(&scan)) {
        gunichar ch = gtk_text_iter_get_char(&scan);
        if (ch != ' ' && ch != '\t') has_text = TRUE;
        len++;
        if (!gtk_text_iter_forward_char(&scan)) break;
    }
    /* Keep every sampled line bounded, including whitespace-only lines. */
    return has_text ? len : 0;
}

void devedit_minimap_draw(cairo_t *cr, GtkTextView *view, guint width,
                          guint height, const char *bg, const char *bar,
                          const char *current, const char *viewport)
{
    GdkRGBA color;
    cairo_save(cr);

    if (gdk_rgba_parse(&color, bg != NULL ? bg : "#2e3436")) {
        cairo_set_source_rgba(cr, color.red, color.green, color.blue, 1.0);
        cairo_rectangle(cr, 0, 0, width, height);
        cairo_fill(cr);
    }
    if (view == NULL || width == 0 || height == 0) {
        cairo_restore(cr);
        return;
    }

    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
    gint n_lines = gtk_text_buffer_get_line_count(buffer);
    if (n_lines <= 0) {
        cairo_restore(cr);
        return;
    }

    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_mark(buffer, &cursor,
        gtk_text_buffer_get_insert(buffer));
    gint cursor_line = gtk_text_iter_get_line(&cursor);

    guint max_rows = height > 0 ? height : 1;
    guint step = minimap_line_step((guint)n_lines, max_rows);
    double row_h = (double)height / (double)n_lines;
    double bar_max = (double)width - 2 * MINIMAP_BAR_X;
    if (bar_max < 1) bar_max = 1;
    guint bar_width_max = (guint)bar_max;

    if (gdk_rgba_parse(&color, bar != NULL ? bar : "#a2a6bc")) {
        for (gint line = 0; line < n_lines; line += (gint)step) {
            GtkTextIter iter;
            gtk_text_buffer_get_iter_at_line(buffer, &iter, line);
            guint len = minimap_line_length(&iter);
            if (len == 0) continue;
            guint w = minimap_bar_width(len, MINIMAP_SCAN_CHARS, bar_width_max);
            if (w == 0) continue;
            double y = (double)line * row_h;
            double h = row_h * step;
            if (h < 1.0) h = 1.0;
            cairo_set_source_rgba(cr, color.red, color.green, color.blue, 0.45);
            cairo_rectangle(cr, MINIMAP_BAR_X, y, (double)w, h);
            cairo_fill(cr);
        }
    }

    /* Draw the cursor line separately so it remains visible even when
     * large documents are sampled at a step greater than one line. */
    GdkRGBA cursor_color;
    if (gdk_rgba_parse(&cursor_color, current != NULL ? current : "#8b9dff")) {
        GtkTextIter cursor_iter;
        gtk_text_buffer_get_iter_at_line(buffer, &cursor_iter, cursor_line);
        guint cursor_len = minimap_line_length(&cursor_iter);
        guint cursor_width = minimap_bar_width(
            cursor_len, MINIMAP_SCAN_CHARS, bar_width_max);
        if (cursor_width < 4) cursor_width = 4;
        if (cursor_width > bar_width_max) cursor_width = bar_width_max;
        double cursor_y = (double)cursor_line * row_h;
        double cursor_h = row_h < 1.0 ? 1.0 : row_h;
        cairo_set_source_rgba(cr, cursor_color.red, cursor_color.green,
                              cursor_color.blue, 0.95);
        cairo_rectangle(cr, MINIMAP_BAR_X, cursor_y,
                        (double)cursor_width, cursor_h);
        cairo_fill(cr);
    }

    /* Viewport indicator: translucent band over the visible line range. */
    GdkRectangle visible;
    gtk_text_view_get_visible_rect(view, &visible);
    GtkTextIter top, bottom;
    gint line_top = 0;
    gtk_text_view_get_line_at_y(view, &top, visible.y, &line_top);
    gtk_text_view_get_line_at_y(view, &bottom, visible.y + visible.height,
                                &line_top);
    gint top_line = gtk_text_iter_get_line(&top);
    gint bottom_line = gtk_text_iter_get_line(&bottom);
    if (bottom_line < top_line) bottom_line = top_line;
    double y1 = (double)top_line * row_h;
    double y2 = ((double)bottom_line + 1.0) * row_h;
    if (y2 > height) y2 = height;
    if (y2 > y1) {
        GdkRGBA vc;
        if (gdk_rgba_parse(&vc, viewport != NULL ? viewport : "#303440")) {
            cairo_set_source_rgba(cr, vc.red, vc.green, vc.blue, 0.25);
            cairo_rectangle(cr, 0, y1, width, y2 - y1);
            cairo_fill(cr);
            if (y2 - y1 > 2.0 && width > 2) {
                cairo_set_source_rgba(cr, vc.red, vc.green, vc.blue, 0.8);
                cairo_set_line_width(cr, 1.0);
                cairo_rectangle(cr, 0.5, y1 + 0.5, width - 1, y2 - y1 - 1);
                cairo_stroke(cr);
            }
        }
    }

    cairo_restore(cr);
}

static gboolean minimap_on_draw(GtkWidget *area, cairo_t *cr, gpointer data)
{
    Minimap *mm = data;
    GtkAllocation alloc;
    gtk_widget_get_allocation(area, &alloc);
    if (alloc.width <= 0 || alloc.height <= 0) return FALSE;
    devedit_minimap_draw(cr, mm->view, (guint)alloc.width, (guint)alloc.height,
                         mm->bg, mm->bar, mm->current, mm->viewport);
    return FALSE;
}

static gboolean minimap_on_button_press(GtkWidget *area, GdkEventButton *ev,
                                        gpointer data)
{
    Minimap *mm = data;
    if (mm->view == NULL || ev->button != 1) return FALSE;
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(mm->view);
    gint n_lines = gtk_text_buffer_get_line_count(buffer);
    if (n_lines <= 0) return FALSE;
    GtkAllocation alloc;
    gtk_widget_get_allocation(area, &alloc);
    if (alloc.height <= 0) return FALSE;
    double frac = ev->y / (double)alloc.height;
    if (frac < 0) frac = 0;
    if (frac > 1) frac = 1;
    gint line = (gint)(frac * n_lines);
    if (line >= n_lines) line = n_lines - 1;
    GtkTextIter iter;
    gtk_text_buffer_get_iter_at_line(buffer, &iter, line);
    gtk_text_view_scroll_to_iter(mm->view, &iter, 0.0, TRUE, 0.5f, 0.5f);
    gtk_widget_queue_draw(area);
    return TRUE;
}

void devedit_minimap_set_palette(GtkWidget *minimap, const char *bg,
                                 const char *bar, const char *current,
                                 const char *viewport)
{
    g_return_if_fail(minimap != NULL);
    Minimap *mm = g_object_get_data(G_OBJECT(minimap), "devedit-minimap");
    if (mm == NULL) return;
    g_free(mm->bg);
    g_free(mm->bar);
    g_free(mm->current);
    g_free(mm->viewport);
    mm->bg = g_strdup(bg);
    mm->bar = g_strdup(bar);
    mm->current = g_strdup(current);
    mm->viewport = g_strdup(viewport);
    gtk_widget_queue_draw(minimap);
}

GtkWidget *devedit_minimap_new(GtkTextView *view)
{
    g_return_val_if_fail(GTK_IS_TEXT_VIEW(view), NULL);
    GtkWidget *area = gtk_drawing_area_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(area),
                                "devedit-minimap");
    gtk_widget_set_size_request(area, MINIMAP_WIDTH, -1);
    gtk_widget_set_tooltip_text(area, "Minimap — click to jump");
    atk_object_set_name(gtk_widget_get_accessible(area), "Minimap");

    Minimap *mm = g_new0(Minimap, 1);
    mm->view = view;
    g_object_add_weak_pointer(G_OBJECT(view), (gpointer *)&mm->view);
    mm->bg = g_strdup("#2e3436");
    mm->bar = g_strdup("#a2a6bc");
    mm->current = g_strdup("#8b9dff");
    mm->viewport = g_strdup("#303440");
    g_object_set_data_full(G_OBJECT(area), "devedit-minimap", mm,
                           (GDestroyNotify)minimap_free);

    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
    g_signal_connect_object(buffer, "changed",
                            G_CALLBACK(minimap_on_buffer_changed), area, 0);
    g_signal_connect_object(buffer, "mark-set",
                            G_CALLBACK(minimap_on_mark_set), area, 0);
    GtkAdjustment *vadj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(view));
    if (vadj != NULL)
        g_signal_connect_object(vadj, "value-changed",
                                G_CALLBACK(minimap_on_vadjustment), area, 0);
    g_signal_connect(area, "draw", G_CALLBACK(minimap_on_draw), mm);
    g_signal_connect(area, "button-press-event",
                     G_CALLBACK(minimap_on_button_press), mm);
    return area;
}

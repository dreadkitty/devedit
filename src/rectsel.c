/* DevEdit rectangular (block) selection logic.
 * Pure GtkTextBuffer operations with no widget lifetime concerns, so
 * they are unit-testable without a display. Columns are counted in
 * characters, not bytes. */

#include "rectsel.h"

void rect_normalize(RectPos a, RectPos b, gint *top, gint *bottom,
                    guint *left, guint *right)
{
    if (a.line <= b.line) {
        *top = a.line;
        *bottom = b.line;
    } else {
        *top = b.line;
        *bottom = a.line;
    }
    if (a.col <= b.col) {
        *left = a.col;
        *right = b.col;
    } else {
        *left = b.col;
        *right = a.col;
    }
}

guint rect_line_length(GtkTextBuffer *buffer, gint line)
{
    GtkTextIter iter;
    gtk_text_buffer_get_iter_at_line(buffer, &iter, line);
    guint len = 0;
    while (!gtk_text_iter_ends_line(&iter)) {
        len++;
        if (!gtk_text_iter_forward_char(&iter)) break;
    }
    return len;
}

/* Extracts the segment of one line between two character columns,
 * clamped to the line's length. */
static gchar *rect_line_segment(GtkTextBuffer *buffer, gint line,
                                guint left, guint right)
{
    guint len = rect_line_length(buffer, line);
    guint l = left < len ? left : len;
    guint r = right < len ? right : len;
    if (r < l) r = l;
    if (r == l) return g_strdup("");
    GtkTextIter start, end;
    gtk_text_buffer_get_iter_at_line(buffer, &start, line);
    gtk_text_iter_forward_chars(&start, l);
    end = start;
    gtk_text_iter_forward_chars(&end, r - l);
    return gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
}

gchar *rect_extract(GtkTextBuffer *buffer, gint top, gint bottom,
                    guint left, guint right)
{
    gint n_lines = gtk_text_buffer_get_line_count(buffer);
    if (top < 0 || top >= n_lines || bottom < top) return g_strdup("");
    if (bottom >= n_lines) bottom = n_lines - 1;
    GString *out = g_string_new(NULL);
    for (gint line = top; line <= bottom; line++) {
        if (line > top) g_string_append_c(out, '\n');
        g_autofree gchar *segment = rect_line_segment(buffer, line, left, right);
        g_string_append(out, segment);
    }
    return g_string_free(out, FALSE);
}

gboolean rect_replace(GtkTextBuffer *buffer, gint top, gint bottom,
                      guint left, guint right, const gchar *text)
{
    gint n_lines = gtk_text_buffer_get_line_count(buffer);
    if (top < 0 || top >= n_lines || bottom < top) return FALSE;
    if (bottom >= n_lines) bottom = n_lines - 1;

    g_auto(GStrv) pieces = g_strsplit(text != NULL ? text : "", "\n", -1);
    guint n_pieces = g_strv_length(pieces);
    guint n_target = (guint)(bottom - top + 1);

    /* Work bottom-up so earlier line indices stay valid while lines
     * above are edited. */
    for (gint line = bottom; line >= top; line--) {
        guint idx = (guint)(line - top);
        guint len = rect_line_length(buffer, line);
        guint l = left < len ? left : len;
        guint r = right < len ? right : len;
        if (r < l) r = l;
        GtkTextIter start, end;
        gtk_text_buffer_get_iter_at_line(buffer, &start, line);
        gtk_text_iter_forward_chars(&start, l);
        end = start;
        gtk_text_iter_forward_chars(&end, r - l);
        gtk_text_buffer_delete(buffer, &start, &end);
        if (idx < n_pieces)
            gtk_text_buffer_insert(buffer, &start, pieces[idx], -1);
    }

    /* Leftover text lines are appended after the block. */
    if (n_pieces > n_target) {
        GtkTextIter ins;
        gtk_text_buffer_get_iter_at_line(buffer, &ins, bottom);
        while (!gtk_text_iter_ends_line(&ins)) {
            if (!gtk_text_iter_forward_char(&ins)) break;
        }
        GString *extra = g_string_new(NULL);
        for (guint i = n_target; i < n_pieces; i++) {
            g_string_append_c(extra, '\n');
            g_string_append(extra, pieces[i]);
        }
        gtk_text_buffer_insert(buffer, &ins, extra->str, -1);
        g_string_free(extra, TRUE);
    }
    return TRUE;
}

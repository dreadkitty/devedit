/* DevEdit sticky scroll context detection. Indentation columns are
 * visual columns with configurable tab stops; blank lines never count
 * as headers and never define the reference indentation. */

#include "sticky.h"

#define STICKY_MAX_BLANK_SKIP 50u

static guint indent_column(GtkTextBuffer *buffer, gint line, guint tab_width)
{
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_line(buffer, &it, line);
    guint col = 0;
    while (!gtk_text_iter_ends_line(&it)) {
        gunichar ch = gtk_text_iter_get_char(&it);
        if (ch == ' ') {
            col++;
        } else if (ch == '\t') {
            col += tab_width - (col % tab_width);
        } else {
            break;
        }
        if (!gtk_text_iter_forward_char(&it)) break;
    }
    return col;
}

static gboolean line_is_blank(GtkTextBuffer *buffer, gint line)
{
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_line(buffer, &it, line);
    while (!gtk_text_iter_ends_line(&it)) {
        gunichar ch = gtk_text_iter_get_char(&it);
        if (ch != ' ' && ch != '\t') return FALSE;
        if (!gtk_text_iter_forward_char(&it)) break;
    }
    return TRUE;
}

gint sticky_header_line(GtkTextBuffer *buffer, gint line, guint tab_width,
                        guint max_lookback)
{
    gint n_lines = gtk_text_buffer_get_line_count(buffer);
    if (line < 0 || line >= n_lines || tab_width == 0) return -1;

    /* Reference indentation comes from the first non-blank line at or
     * below the given line, so a blank viewport top does not flicker. */
    gint ref = line;
    guint skipped = 0;
    while (ref < n_lines && line_is_blank(buffer, ref) &&
           skipped < STICKY_MAX_BLANK_SKIP) {
        ref++;
        skipped++;
    }
    if (ref >= n_lines) return -1;
    guint ref_indent = indent_column(buffer, ref, tab_width);
    if (ref_indent == 0) return -1;

    guint looked = 0;
    for (gint i = ref - 1; i >= 0 && looked < max_lookback; i--, looked++) {
        if (line_is_blank(buffer, i)) continue;
        if (indent_column(buffer, i, tab_width) < ref_indent)
            return i;
    }
    return -1;
}

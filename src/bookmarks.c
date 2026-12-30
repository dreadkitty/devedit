#include "bookmarks.h"

struct _DevBookmarks {
    GtkTextBuffer *buffer;
    GPtrArray *marks; /* borrowed GtkTextMark pointers, owned by the buffer */
};

DevBookmarks *dev_bookmarks_new(GtkTextBuffer *buffer)
{
    g_return_val_if_fail(GTK_IS_TEXT_BUFFER(buffer), NULL);
    DevBookmarks *bs = g_new0(DevBookmarks, 1);
    bs->buffer = buffer;
    bs->marks = g_ptr_array_new();
    return bs;
}

void dev_bookmarks_free(DevBookmarks *bs)
{
    if (bs == NULL) return;
    dev_bookmarks_clear(bs);
    g_ptr_array_unref(bs->marks);
    g_free(bs);
}

gboolean dev_bookmarks_toggle(DevBookmarks *bs)
{
    g_return_val_if_fail(bs != NULL, FALSE);
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_mark(bs->buffer, &cursor,
                                     gtk_text_buffer_get_insert(bs->buffer));
    gint line = gtk_text_iter_get_line(&cursor);
    for (guint i = 0; i < bs->marks->len; i++) {
        GtkTextMark *m = g_ptr_array_index(bs->marks, i);
        GtkTextIter mi;
        gtk_text_buffer_get_iter_at_mark(bs->buffer, &mi, m);
        if (gtk_text_iter_get_line(&mi) == line) {
            gtk_text_buffer_delete_mark(bs->buffer, m);
            g_ptr_array_remove_index(bs->marks, i);
            return FALSE;
        }
    }
    GtkTextIter start;
    gtk_text_buffer_get_iter_at_line(bs->buffer, &start, line);
    GtkTextMark *m = gtk_text_buffer_create_mark(bs->buffer, NULL, &start, FALSE);
    g_ptr_array_add(bs->marks, m);
    return TRUE;
}

gboolean dev_bookmarks_next(DevBookmarks *bs, gboolean forward)
{
    g_return_val_if_fail(bs != NULL, FALSE);
    if (bs->marks->len == 0) return FALSE;
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_mark(bs->buffer, &cursor,
                                     gtk_text_buffer_get_insert(bs->buffer));
    gint cursor_off = gtk_text_iter_get_offset(&cursor);
    GtkTextMark *best = NULL;
    gint best_off = 0;
    for (guint i = 0; i < bs->marks->len; i++) {
        GtkTextMark *m = g_ptr_array_index(bs->marks, i);
        GtkTextIter mi;
        gtk_text_buffer_get_iter_at_mark(bs->buffer, &mi, m);
        gint off = gtk_text_iter_get_offset(&mi);
        if (forward) {
            if (off > cursor_off && (best == NULL || off < best_off)) {
                best = m;
                best_off = off;
            }
        } else {
            if (off < cursor_off && (best == NULL || off > best_off)) {
                best = m;
                best_off = off;
            }
        }
    }
    if (best == NULL) {
        /* Wrap around to the farthest bookmark in the search direction. */
        for (guint i = 0; i < bs->marks->len; i++) {
            GtkTextMark *m = g_ptr_array_index(bs->marks, i);
            GtkTextIter mi;
            gtk_text_buffer_get_iter_at_mark(bs->buffer, &mi, m);
            gint off = gtk_text_iter_get_offset(&mi);
            if (best == NULL ||
                (forward ? off < best_off : off > best_off)) {
                best = m;
                best_off = off;
            }
        }
    }
    if (best == NULL) return FALSE;
    GtkTextIter mi;
    gtk_text_buffer_get_iter_at_mark(bs->buffer, &mi, best);
    gtk_text_buffer_place_cursor(bs->buffer, &mi);
    return TRUE;
}

void dev_bookmarks_clear(DevBookmarks *bs)
{
    g_return_if_fail(bs != NULL);
    for (guint i = 0; i < bs->marks->len; i++)
        gtk_text_buffer_delete_mark(bs->buffer, g_ptr_array_index(bs->marks, i));
    g_ptr_array_set_size(bs->marks, 0);
}

guint dev_bookmarks_count(DevBookmarks *bs)
{
    g_return_val_if_fail(bs != NULL, 0);
    return bs->marks->len;
}

static gint compare_line_numbers(gconstpointer a, gconstpointer b)
{
    gint left = *(const gint *)a;
    gint right = *(const gint *)b;
    return left < right ? -1 : left > right ? 1 : 0;
}

void dev_bookmarks_lines(DevBookmarks *bs, GArray *lines)
{
    g_return_if_fail(bs != NULL);
    if (lines == NULL) return;
    for (guint i = 0; i < bs->marks->len; i++) {
        GtkTextMark *m = g_ptr_array_index(bs->marks, i);
        GtkTextIter mi;
        gtk_text_buffer_get_iter_at_mark(bs->buffer, &mi, m);
        gint line = gtk_text_iter_get_line(&mi) + 1;
        g_array_append_val(lines, line);
    }
    g_array_sort(lines, compare_line_numbers);
}

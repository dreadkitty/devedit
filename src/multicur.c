/* DevEdit multi-cursor model. See multicur.h for the design: cursors
 * are right-gravity GtkTextMarks, so edits at any cursor keep every
 * other cursor's position correct without reordering work. */

#include "multicur.h"

struct MultiCur {
    GtkTextBuffer *buffer;
    GArray *marks; /* of GtkTextMark* */
};

static void mark_line_col(GtkTextBuffer *buffer, GtkTextMark *mark,
                          gint *line, guint *col)
{
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(buffer, &it, mark);
    *line = gtk_text_iter_get_line(&it);
    *col = (guint)gtk_text_iter_get_line_offset(&it);
}

static void mark_set_line_col(GtkTextBuffer *buffer, GtkTextMark *mark,
                              gint line, guint col)
{
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_line(buffer, &it, line);
    guint len = 0;
    GtkTextIter scan = it;
    while (!gtk_text_iter_ends_line(&scan)) {
        len++;
        if (!gtk_text_iter_forward_char(&scan)) break;
    }
    if (col > len) col = len;
    gtk_text_iter_forward_chars(&it, col);
    gtk_text_buffer_move_mark(buffer, mark, &it);
}

static void multicur_remove_duplicates(MultiCur *mc)
{
    if (mc == NULL) return;
    for (guint i = 0; i < mc->marks->len; i++) {
        GtkTextIter a;
        gtk_text_buffer_get_iter_at_mark(mc->buffer, &a,
            g_array_index(mc->marks, GtkTextMark *, i));
        for (guint j = i + 1; j < mc->marks->len; ) {
            GtkTextIter b;
            GtkTextMark *mark = g_array_index(mc->marks, GtkTextMark *, j);
            gtk_text_buffer_get_iter_at_mark(mc->buffer, &b, mark);
            if (gtk_text_iter_equal(&a, &b)) {
                gtk_text_buffer_delete_mark(mc->buffer, mark);
                g_array_remove_index(mc->marks, j);
            } else {
                j++;
            }
        }
    }
}

MultiCur *multicur_new(GtkTextBuffer *buffer)
{
    g_return_val_if_fail(GTK_IS_TEXT_BUFFER(buffer), NULL);
    MultiCur *mc = g_new0(MultiCur, 1);
    mc->buffer = buffer;
    mc->marks = g_array_new(FALSE, FALSE, sizeof(GtkTextMark *));
    return mc;
}

void multicur_free(MultiCur *mc)
{
    if (mc == NULL) return;
    multicur_clear(mc);
    g_array_free(mc->marks, TRUE);
    g_free(mc);
}

guint multicur_count(const MultiCur *mc)
{
    return mc != NULL ? mc->marks->len : 0;
}

GtkTextMark *multicur_mark_at(MultiCur *mc, guint i)
{
    if (mc == NULL || i >= mc->marks->len) return NULL;
    return g_array_index(mc->marks, GtkTextMark *, i);
}

void multicur_toggle_at(MultiCur *mc, gint line, guint col)
{
    g_return_if_fail(mc != NULL);
    for (guint i = 0; i < mc->marks->len; i++) {
        GtkTextMark *mark = g_array_index(mc->marks, GtkTextMark *, i);
        gint ml;
        guint mcol;
        mark_line_col(mc->buffer, mark, &ml, &mcol);
        if (ml == line && (mcol == col || mcol + 1 == col || col + 1 == mcol)) {
            gtk_text_buffer_delete_mark(mc->buffer, mark);
            g_array_remove_index(mc->marks, i);
            return;
        }
    }
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_line(mc->buffer, &it, line);
    guint len = 0;
    GtkTextIter scan = it;
    while (!gtk_text_iter_ends_line(&scan)) {
        len++;
        if (!gtk_text_iter_forward_char(&scan)) break;
    }
    if (col > len) col = len;
    gtk_text_iter_forward_chars(&it, col);
    GtkTextIter primary;
    gtk_text_buffer_get_iter_at_mark(mc->buffer, &primary,
        gtk_text_buffer_get_insert(mc->buffer));
    if (gtk_text_iter_equal(&it, &primary)) return;
    /* Right gravity: the mark advances past text inserted at it. */
    GtkTextMark *mark =
        gtk_text_buffer_create_mark(mc->buffer, NULL, &it, FALSE);
    g_array_append_val(mc->marks, mark);
}

gboolean multicur_remove_at(MultiCur *mc, gint line, guint col)
{
    if (mc == NULL) return FALSE;
    for (guint i = 0; i < mc->marks->len; i++) {
        GtkTextMark *mark = g_array_index(mc->marks, GtkTextMark *, i);
        gint mark_line;
        guint mark_col;
        mark_line_col(mc->buffer, mark, &mark_line, &mark_col);
        if (mark_line == line && mark_col == col) {
            gtk_text_buffer_delete_mark(mc->buffer, mark);
            g_array_remove_index(mc->marks, i);
            return TRUE;
        }
    }
    return FALSE;
}

void multicur_clear(MultiCur *mc)
{
    if (mc == NULL) return;
    for (guint i = 0; i < mc->marks->len; i++) {
        gtk_text_buffer_delete_mark(mc->buffer,
            g_array_index(mc->marks, GtkTextMark *, i));
    }
    g_array_set_size(mc->marks, 0);
}

gboolean multicur_insert_text(MultiCur *mc, const gchar *text)
{
    if (mc == NULL || mc->marks->len == 0 || text == NULL || *text == 0)
        return FALSE;
    multicur_remove_duplicates(mc);
    /* One user action per keypress, so undo reverts every cursor's edit
     * in a single step instead of one undo per cursor. */
    gtk_text_buffer_begin_user_action(mc->buffer);
    for (guint i = 0; i < mc->marks->len; i++) {
        GtkTextMark *mark = g_array_index(mc->marks, GtkTextMark *, i);
        GtkTextIter it;
        gtk_text_buffer_get_iter_at_mark(mc->buffer, &it, mark);
        gtk_text_buffer_insert(mc->buffer, &it, text, -1);
    }
    gtk_text_buffer_end_user_action(mc->buffer);
    multicur_remove_duplicates(mc);
    return TRUE;
}

gboolean multicur_backspace(MultiCur *mc)
{
    if (mc == NULL || mc->marks->len == 0) return FALSE;
    multicur_remove_duplicates(mc);
    gboolean any = FALSE;
    gtk_text_buffer_begin_user_action(mc->buffer);
    for (guint i = 0; i < mc->marks->len; i++) {
        GtkTextMark *mark = g_array_index(mc->marks, GtkTextMark *, i);
        GtkTextIter m, b;
        gtk_text_buffer_get_iter_at_mark(mc->buffer, &m, mark);
        b = m;
        if (gtk_text_iter_backward_char(&b)) {
            gtk_text_buffer_delete(mc->buffer, &b, &m);
            any = TRUE;
        }
    }
    gtk_text_buffer_end_user_action(mc->buffer);
    multicur_remove_duplicates(mc);
    return any;
}

gboolean multicur_delete_forward(MultiCur *mc)
{
    if (mc == NULL || mc->marks->len == 0) return FALSE;
    multicur_remove_duplicates(mc);
    gboolean any = FALSE;
    gtk_text_buffer_begin_user_action(mc->buffer);
    for (guint i = 0; i < mc->marks->len; i++) {
        GtkTextMark *mark = g_array_index(mc->marks, GtkTextMark *, i);
        GtkTextIter m, f;
        gtk_text_buffer_get_iter_at_mark(mc->buffer, &m, mark);
        f = m;
        if (gtk_text_iter_forward_char(&f)) {
            gtk_text_buffer_delete(mc->buffer, &m, &f);
            any = TRUE;
        }
    }
    gtk_text_buffer_end_user_action(mc->buffer);
    multicur_remove_duplicates(mc);
    return any;
}

gboolean multicur_move(MultiCur *mc, MultiCurMove dir)
{
    if (mc == NULL || mc->marks->len == 0) return FALSE;
    multicur_remove_duplicates(mc);
    for (guint i = 0; i < mc->marks->len; i++) {
        GtkTextMark *mark = g_array_index(mc->marks, GtkTextMark *, i);
        if (dir == MC_LEFT || dir == MC_RIGHT) {
            GtkTextIter it;
            gtk_text_buffer_get_iter_at_mark(mc->buffer, &it, mark);
            if (dir == MC_LEFT)
                gtk_text_iter_backward_char(&it);
            else
                gtk_text_iter_forward_char(&it);
            gtk_text_buffer_move_mark(mc->buffer, mark, &it);
        } else {
            gint line;
            guint col;
            mark_line_col(mc->buffer, mark, &line, &col);
            gint target = line + (dir == MC_UP ? -1 : 1);
            gint n_lines = gtk_text_buffer_get_line_count(mc->buffer);
            if (target < 0) target = 0;
            if (target >= n_lines) target = n_lines - 1;
            mark_set_line_col(mc->buffer, mark, target, col);
        }
    }
    multicur_remove_duplicates(mc);
    return TRUE;
}

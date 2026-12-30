#include "edit_commands.h"

#include <string.h>

/* gtk_text_iter_forward_to_line_end() can advance past an empty line.
 * Keep the iterator on its original line in that case. */
static void line_end(GtkTextIter *iter)
{
    if (!gtk_text_iter_ends_line(iter))
        gtk_text_iter_forward_to_line_end(iter);
}

static void selected_lines(GtkTextBuffer *buffer, gint *first, gint *last)
{
    GtkTextIter start, end;
    if (!gtk_text_buffer_get_selection_bounds(buffer, &start, &end)) {
        gtk_text_buffer_get_iter_at_mark(buffer, &start,
                                        gtk_text_buffer_get_insert(buffer));
        end = start;
    }
    *first = gtk_text_iter_get_line(&start);
    *last = gtk_text_iter_get_line(&end);
    /* A selection ending at column zero does not include that line. */
    if (*last > *first && gtk_text_iter_get_line_offset(&end) == 0)
        --*last;
}

typedef struct {
    gint line;
    gint column;
} TextPosition;

static TextPosition get_position(GtkTextBuffer *buffer, GtkTextMark *mark)
{
    GtkTextIter iter;
    gtk_text_buffer_get_iter_at_mark(buffer, &iter, mark);
    TextPosition pos = { gtk_text_iter_get_line(&iter),
                         gtk_text_iter_get_line_offset(&iter) };
    return pos;
}

static void iter_at_position(GtkTextBuffer *buffer, GtkTextIter *iter,
                             TextPosition pos, gint delta)
{
    gint lines = gtk_text_buffer_get_line_count(buffer);
    gint line = pos.line + delta;
    if (line >= lines) {
        gtk_text_buffer_get_end_iter(buffer, iter);
        return;
    }
    if (line < 0) line = 0;
    gtk_text_buffer_get_iter_at_line(buffer, iter, line);
    GtkTextIter end = *iter;
    line_end(&end);
    gint length = gtk_text_iter_get_offset(&end) - gtk_text_iter_get_offset(iter);
    gtk_text_iter_forward_chars(iter, MIN(pos.column, length));
}

gboolean dev_edit_move_lines(GtkTextBuffer *buffer, gint direction)
{
    g_return_val_if_fail(GTK_IS_TEXT_BUFFER(buffer), FALSE);
    if (direction != -1 && direction != 1) return FALSE;

    gint first, last;
    selected_lines(buffer, &first, &last);
    gint count = gtk_text_buffer_get_line_count(buffer);
    if ((direction < 0 && first == 0) ||
        (direction > 0 && last >= count - 1))
        return FALSE;

    TextPosition insert = get_position(buffer, gtk_text_buffer_get_insert(buffer));
    TextPosition bound = get_position(buffer, gtk_text_buffer_get_selection_bound(buffer));
    GtkTextIter start, end;
    gtk_text_buffer_get_iter_at_line(buffer, &start, MIN(first, first + direction));
    gtk_text_buffer_get_iter_at_line(buffer, &end, MAX(last, last + direction));
    line_end(&end);
    g_autofree gchar *original = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    gchar *separator = direction < 0 ? strchr(original, '\n') : strrchr(original, '\n');
    if (separator == NULL) return FALSE;
    *separator = '\0';
    g_autofree gchar *replacement = g_strdup_printf("%s\n%s", separator + 1, original);

    gtk_text_buffer_begin_user_action(buffer);
    gtk_text_buffer_delete(buffer, &start, &end);
    gtk_text_buffer_insert(buffer, &start, replacement, -1);
    iter_at_position(buffer, &start, insert, direction);
    iter_at_position(buffer, &end, bound, direction);
    gtk_text_buffer_select_range(buffer, &start, &end);
    gtk_text_buffer_end_user_action(buffer);
    return TRUE;
}

gboolean dev_edit_delete_lines(GtkTextBuffer *buffer)
{
    g_return_val_if_fail(GTK_IS_TEXT_BUFFER(buffer), FALSE);
    gint first, last;
    selected_lines(buffer, &first, &last);
    GtkTextIter start, end;
    gtk_text_buffer_get_iter_at_line(buffer, &start, first);
    if (last < gtk_text_buffer_get_line_count(buffer) - 1) {
        gtk_text_buffer_get_iter_at_line(buffer, &end, last + 1);
    } else {
        gtk_text_buffer_get_end_iter(buffer, &end);
        /* Removing the last line also removes its preceding newline. */
        if (first > 0) gtk_text_iter_backward_char(&start);
    }
    if (gtk_text_iter_equal(&start, &end)) return FALSE;
    gtk_text_buffer_begin_user_action(buffer);
    gtk_text_buffer_delete(buffer, &start, &end);
    gtk_text_buffer_end_user_action(buffer);
    return TRUE;
}

static gchar closing_pair(gunichar c)
{
    switch (c) {
    case '(': return ')';
    case '[': return ']';
    case '{': return '}';
    case '"': return '"';
    case '\'': return '\'';
    default: return 0;
    }
}

static gboolean matching_pair(gunichar left, gunichar right)
{
    gchar close = closing_pair(left);
    return close != 0 && (gunichar)(guchar)close == right;
}

gboolean dev_edit_handle_pair_key(GtkTextView *view, GdkEventKey *event)
{
    g_return_val_if_fail(GTK_IS_TEXT_VIEW(view) && event != NULL, FALSE);
    if (!gtk_text_view_get_editable(view) ||
        (event->state & (GDK_CONTROL_MASK | GDK_MOD1_MASK | GDK_SUPER_MASK |
                         GDK_META_MASK | GDK_HYPER_MASK | GDK_MOD4_MASK |
                         GDK_MOD5_MASK)) != 0)
        return FALSE;
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
    GtkTextIter start, end;
    gboolean selected = gtk_text_buffer_get_selection_bounds(buffer, &start, &end);
    if (!selected)
        gtk_text_buffer_get_iter_at_mark(buffer, &start, gtk_text_buffer_get_insert(buffer));

    if (event->keyval == GDK_KEY_BackSpace && !selected) {
        if (gtk_text_iter_is_start(&start) || gtk_text_iter_is_end(&start))
            return FALSE;
        GtkTextIter before = start;
        gtk_text_iter_backward_char(&before);
        if (!matching_pair(gtk_text_iter_get_char(&before), gtk_text_iter_get_char(&start)))
            return FALSE;
        end = start;
        gtk_text_iter_forward_char(&end);
        gtk_text_buffer_begin_user_action(buffer);
        gtk_text_buffer_delete(buffer, &before, &end);
        gtk_text_buffer_end_user_action(buffer);
        return TRUE;
    }

    gunichar key = gdk_keyval_to_unicode(event->keyval);
    gchar close = closing_pair(key);
    if (!selected && !gtk_text_iter_is_end(&start) &&
        (key == ')' || key == ']' || key == '}' || key == '"' || key == '\'') &&
        gtk_text_iter_get_char(&start) == key) {
        gtk_text_iter_forward_char(&start);
        gtk_text_buffer_place_cursor(buffer, &start);
        return TRUE;
    }
    if (close == 0) return FALSE;
    if (!selected && (key == '"' || key == '\'')) {
        GtkTextIter before = start;
        if (gtk_text_iter_backward_char(&before)) {
            gunichar prev = gtk_text_iter_get_char(&before);
            /* Avoid pairing apostrophes in words or escaped quotes. */
            if (prev == '\\' || g_unichar_isalnum(prev) || prev == '_')
                return FALSE;
        }
    }

    gchar pair[] = { (gchar)key, close, 0 };
    gtk_text_buffer_begin_user_action(buffer);
    if (selected) {
        gint offset = gtk_text_iter_get_offset(&start);
        g_autofree gchar *text = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
        g_autofree gchar *wrapped = g_strdup_printf("%c%s%c", pair[0], text, pair[1]);
        gint chars = (gint)g_utf8_strlen(text, -1);
        gtk_text_buffer_delete(buffer, &start, &end);
        gtk_text_buffer_insert(buffer, &start, wrapped, -1);
        gtk_text_buffer_get_iter_at_offset(buffer, &start, offset + 1);
        gtk_text_buffer_get_iter_at_offset(buffer, &end, offset + 1 + chars);
        gtk_text_buffer_select_range(buffer, &end, &start);
    } else {
        gtk_text_buffer_insert(buffer, &start, pair, -1);
        gtk_text_iter_backward_char(&start);
        gtk_text_buffer_place_cursor(buffer, &start);
    }
    gtk_text_buffer_end_user_action(buffer);
    return TRUE;
}

gboolean dev_edit_kill_line(GtkTextBuffer *buffer)
{
    g_return_val_if_fail(GTK_IS_TEXT_BUFFER(buffer), FALSE);
    GtkTextIter cursor, end;
    gtk_text_buffer_get_iter_at_mark(buffer, &cursor,
                                     gtk_text_buffer_get_insert(buffer));
    end = cursor;
    line_end(&end);
    if (gtk_text_iter_equal(&cursor, &end)) {
        if (gtk_text_iter_is_end(&cursor)) return FALSE;
        end = cursor;
        gtk_text_iter_forward_char(&end);
    }
    gtk_text_buffer_begin_user_action(buffer);
    gtk_text_buffer_delete(buffer, &cursor, &end);
    gtk_text_buffer_end_user_action(buffer);
    return TRUE;
}

static void strip_line_end(gchar *s, gboolean leading)
{
    gsize len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t'))
        s[--len] = '\0';
    if (leading) {
        gchar *p = s;
        while (*p == ' ' || *p == '\t') p++;
        if (p != s) memmove(s, p, strlen(p) + 1);
    }
}

gboolean dev_edit_join_lines(GtkTextBuffer *buffer)
{
    g_return_val_if_fail(GTK_IS_TEXT_BUFFER(buffer), FALSE);
    gint first, last;
    selected_lines(buffer, &first, &last);
    if (first == last) {
        if (last >= gtk_text_buffer_get_line_count(buffer) - 1) return FALSE;
        last++;
    }
    GtkTextIter start, end;
    gtk_text_buffer_get_iter_at_line(buffer, &start, first);
    gtk_text_buffer_get_iter_at_line(buffer, &end, last);
    line_end(&end);
    g_autofree gchar *text = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    GString *joined = g_string_new(NULL);
    gboolean first_out = TRUE;
    gchar *save = NULL;
    for (gchar *tok = strtok_r(text, "\n", &save); tok != NULL;
         tok = strtok_r(NULL, "\n", &save)) {
        strip_line_end(tok, !first_out);
        if (*tok == 0) continue;
        if (!first_out) g_string_append_c(joined, ' ');
        g_string_append(joined, tok);
        first_out = FALSE;
    }
    gtk_text_buffer_begin_user_action(buffer);
    gtk_text_buffer_delete(buffer, &start, &end);
    gtk_text_buffer_insert(buffer, &start, joined->str, -1);
    gtk_text_buffer_end_user_action(buffer);
    g_string_free(joined, TRUE);
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_line(buffer, &cursor, first);
    line_end(&cursor);
    gtk_text_buffer_place_cursor(buffer, &cursor);
    return TRUE;
}

gboolean dev_edit_trim_trailing(GtkTextBuffer *buffer)
{
    g_return_val_if_fail(GTK_IS_TEXT_BUFFER(buffer), FALSE);
    GtkTextIter s, e;
    gboolean selected = gtk_text_buffer_get_selection_bounds(buffer, &s, &e);
    gint first, last;
    if (selected) {
        selected_lines(buffer, &first, &last);
    } else {
        first = 0;
        last = gtk_text_buffer_get_line_count(buffer) - 1;
    }
    gboolean changed = FALSE;
    gtk_text_buffer_begin_user_action(buffer);
    for (gint l = first; l <= last; l++) {
        GtkTextIter a, z, t;
        gtk_text_buffer_get_iter_at_line(buffer, &a, l);
        z = a;
        line_end(&z);
        t = z;
        while (!gtk_text_iter_is_start(&t)) {
            GtkTextIter prev = t;
            gtk_text_iter_backward_char(&prev);
            gunichar c = gtk_text_iter_get_char(&prev);
            if (c != ' ' && c != '\t') break;
            t = prev;
        }
        if (!gtk_text_iter_equal(&t, &z)) {
            gtk_text_buffer_delete(buffer, &t, &z);
            changed = TRUE;
        }
    }
    gtk_text_buffer_end_user_action(buffer);
    return changed;
}

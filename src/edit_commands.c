#define _POSIX_C_SOURCE 200809L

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

static gchar *title_case_text(const gchar *text)
{
    GString *out = g_string_new(NULL);
    gboolean word_start = TRUE;
    const gchar *p = text;
    while (*p != '\0') {
        gunichar c = g_utf8_get_char(p);
        if (g_unichar_isalpha(c)) {
            g_string_append_unichar(out,
                word_start ? g_unichar_totitle(c) : g_unichar_tolower(c));
            word_start = FALSE;
        } else {
            g_string_append_unichar(out, c);
            word_start = TRUE;
        }
        p = g_utf8_next_char(p);
    }
    return g_string_free(out, FALSE);
}

gboolean dev_edit_change_case(GtkTextBuffer *buffer, DevEditCaseMode mode)
{
    g_return_val_if_fail(GTK_IS_TEXT_BUFFER(buffer), FALSE);
    GtkTextIter s, e;
    if (!gtk_text_buffer_get_selection_bounds(buffer, &s, &e)) {
        gtk_text_buffer_get_iter_at_mark(buffer, &s,
                                         gtk_text_buffer_get_insert(buffer));
        if (!gtk_text_iter_inside_word(&s)) return FALSE;
        e = s;
        gtk_text_iter_backward_word_start(&s);
        gtk_text_iter_forward_word_end(&e);
    }
    g_autofree gchar *text = gtk_text_buffer_get_text(buffer, &s, &e, TRUE);
    g_autofree gchar *converted = NULL;
    if (mode == DEV_EDIT_CASE_UPPER) converted = g_utf8_strup(text, -1);
    else if (mode == DEV_EDIT_CASE_LOWER) converted = g_utf8_strdown(text, -1);
    else converted = title_case_text(text);
    if (converted == NULL || g_strcmp0(text, converted) == 0) return FALSE;
    gint start_off = gtk_text_iter_get_offset(&s);
    gint chars = (gint)g_utf8_strlen(converted, -1);
    gtk_text_buffer_begin_user_action(buffer);
    gtk_text_buffer_delete(buffer, &s, &e);
    gtk_text_buffer_insert(buffer, &s, converted, -1);
    gtk_text_buffer_end_user_action(buffer);
    GtkTextIter ns, ne;
    gtk_text_buffer_get_iter_at_offset(buffer, &ns, start_off);
    gtk_text_buffer_get_iter_at_offset(buffer, &ne, start_off + chars);
    gtk_text_buffer_select_range(buffer, &ns, &ne);
    return TRUE;
}

static gint compare_lines(gconstpointer a, gconstpointer b)
{
    return g_utf8_collate(*(const gchar *const *)a, *(const gchar *const *)b);
}

gboolean dev_edit_sort_lines(GtkTextBuffer *buffer)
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
    if (last <= first) return FALSE;
    GtkTextIter start, end;
    gtk_text_buffer_get_iter_at_line(buffer, &start, first);
    gtk_text_buffer_get_iter_at_line(buffer, &end, last);
    line_end(&end);
    g_autofree gchar *text = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    gsize text_len = strlen(text);
    gboolean trailing_nl = text_len > 0 && text[text_len - 1] == '\n';
    if (trailing_nl) text[--text_len] = '\0';
    g_autoptr(GPtrArray) lines = g_ptr_array_new_with_free_func(g_free);
    const gchar *line = text;
    for (;;) {
        const gchar *nl = strchr(line, '\n');
        if (nl == NULL) {
            g_ptr_array_add(lines, g_strdup(line));
            break;
        }
        g_ptr_array_add(lines, g_strndup(line, (gsize)(nl - line)));
        line = nl + 1;
    }
    if (lines->len < 2) return FALSE;
    g_ptr_array_sort(lines, compare_lines);
    GString *sorted = g_string_new(NULL);
    for (guint i = 0; i < lines->len; i++) {
        if (i > 0) g_string_append_c(sorted, '\n');
        g_string_append(sorted, g_ptr_array_index(lines, i));
    }
    if (trailing_nl) g_string_append_c(sorted, '\n');
    gtk_text_buffer_begin_user_action(buffer);
    gtk_text_buffer_delete(buffer, &start, &end);
    gtk_text_buffer_insert(buffer, &start, sorted->str, -1);
    gtk_text_buffer_end_user_action(buffer);
    g_string_free(sorted, TRUE);
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_line(buffer, &cursor, first);
    gtk_text_buffer_place_cursor(buffer, &cursor);
    return TRUE;
}

gboolean dev_edit_kill_line_backward(GtkTextBuffer *buffer)
{
    g_return_val_if_fail(GTK_IS_TEXT_BUFFER(buffer), FALSE);
    GtkTextIter cursor, start;
    gtk_text_buffer_get_iter_at_mark(buffer, &cursor,
                                     gtk_text_buffer_get_insert(buffer));
    start = cursor;
    gtk_text_buffer_get_iter_at_line(buffer, &start,
                                     gtk_text_iter_get_line(&cursor));
    if (gtk_text_iter_equal(&cursor, &start)) {
        if (gtk_text_iter_is_start(&cursor)) return FALSE;
        start = cursor;
        gtk_text_iter_backward_char(&start);
    }
    gtk_text_buffer_begin_user_action(buffer);
    gtk_text_buffer_delete(buffer, &start, &cursor);
    gtk_text_buffer_end_user_action(buffer);
    return TRUE;
}

static gboolean is_open_bracket(gunichar c)
{
    return c == '(' || c == '[' || c == '{';
}

static gboolean is_close_bracket(gunichar c)
{
    return c == ')' || c == ']' || c == '}';
}

typedef struct {
    gunichar ch;
    gint pos;
} BracketMark;

gboolean dev_edit_find_matching_bracket(GtkTextBuffer *buffer, GtkTextIter *match)
{
    g_return_val_if_fail(GTK_IS_TEXT_BUFFER(buffer) && match != NULL, FALSE);
    GtkTextIter cursor, target;
    gtk_text_buffer_get_iter_at_mark(buffer, &cursor,
                                     gtk_text_buffer_get_insert(buffer));
    target = cursor;
    gunichar tc = gtk_text_iter_get_char(&target);
    if (!is_open_bracket(tc) && !is_close_bracket(tc)) {
        if (gtk_text_iter_is_start(&cursor)) return FALSE;
        target = cursor;
        gtk_text_iter_backward_char(&target);
        tc = gtk_text_iter_get_char(&target);
        if (!is_open_bracket(tc) && !is_close_bracket(tc)) return FALSE;
    }
    gint target_off = gtk_text_iter_get_offset(&target);
    gboolean target_is_open = is_open_bracket(tc);

    GtkTextIter s, e;
    gtk_text_buffer_get_bounds(buffer, &s, &e);
    g_autofree gchar *text = gtk_text_buffer_get_text(buffer, &s, &e, TRUE);

    GArray *stack = g_array_new(FALSE, FALSE, sizeof(BracketMark));
    gunichar quote = 0;
    gboolean escape = FALSE, line_comment = FALSE, block_comment = FALSE;
    gboolean found = FALSE;
    gint match_off = -1;
    const gchar *p = text;
    gint i = 0;
    while (*p != '\0' && !found) {
        gunichar ch = g_utf8_get_char(p);
        const gchar *np = g_utf8_next_char(p);
        gunichar next = *np != '\0' ? g_utf8_get_char(np) : 0;
        if (quote != 0) {
            if (escape) escape = FALSE;
            else if (ch == '\\') escape = TRUE;
            else if (ch == quote) quote = 0;
        } else if (line_comment) {
            if (ch == '\n') line_comment = FALSE;
        } else if (block_comment) {
            if (ch == '*' && next == '/') {
                block_comment = FALSE;
                p = g_utf8_next_char(np);
                i += 2;
                continue;
            }
        } else if (ch == '/' && next == '/') {
            line_comment = TRUE;
            p = g_utf8_next_char(np);
            i += 2;
            continue;
        } else if (ch == '/' && next == '*') {
            block_comment = TRUE;
            p = g_utf8_next_char(np);
            i += 2;
            continue;
        } else if (ch == '"' || ch == '\'') {
            quote = ch;
        } else if (is_open_bracket(ch)) {
            BracketMark mark = { ch, i };
            g_array_append_val(stack, mark);
        } else if (is_close_bracket(ch)) {
            if (stack->len == 0) {
                if (i == target_off) break;
            } else {
                BracketMark top = g_array_index(stack, BracketMark, stack->len - 1);
                if (closing_pair(top.ch) != (gchar)ch) break;
                g_array_remove_index(stack, stack->len - 1);
                if (!target_is_open && i == target_off) {
                    match_off = top.pos;
                    found = TRUE;
                } else if (target_is_open && top.pos == target_off) {
                    match_off = i;
                    found = TRUE;
                }
            }
        }
        p = g_utf8_next_char(p);
        i++;
    }
    g_array_free(stack, TRUE);
    if (!found) return FALSE;
    gtk_text_buffer_get_iter_at_offset(buffer, match, match_off);
    return TRUE;
}

static gboolean word_char(gunichar c)
{
    GUnicodeType type = g_unichar_type(c);
    return c == '_' || g_unichar_isalnum(c) ||
           type == G_UNICODE_NON_SPACING_MARK ||
           type == G_UNICODE_SPACING_MARK ||
           type == G_UNICODE_ENCLOSING_MARK;
}

static gunichar char_before(const GtkTextIter *iter)
{
    GtkTextIter tmp = *iter;
    gtk_text_iter_backward_char(&tmp);
    return gtk_text_iter_get_char(&tmp);
}

gboolean dev_edit_delete_word_forward(GtkTextBuffer *buffer)
{
    if (gtk_text_buffer_delete_selection(buffer, TRUE, TRUE)) return TRUE;
    GtkTextIter start, end;
    gtk_text_buffer_get_iter_at_mark(buffer, &end,
                                     gtk_text_buffer_get_insert(buffer));
    if (gtk_text_iter_is_end(&end)) return FALSE;
    start = end;
    if (word_char(gtk_text_iter_get_char(&end))) {
        while (!gtk_text_iter_is_end(&end) &&
               word_char(gtk_text_iter_get_char(&end)))
            gtk_text_iter_forward_char(&end);
    } else if (g_unichar_isspace(gtk_text_iter_get_char(&end))) {
        while (!gtk_text_iter_is_end(&end) &&
               g_unichar_isspace(gtk_text_iter_get_char(&end)))
            gtk_text_iter_forward_char(&end);
        while (!gtk_text_iter_is_end(&end) &&
               word_char(gtk_text_iter_get_char(&end)))
            gtk_text_iter_forward_char(&end);
    } else {
        /* Ctrl+Delete on punctuation should remove the punctuation run,
         * rather than becoming a surprising no-op. */
        while (!gtk_text_iter_is_end(&end) &&
               !g_unichar_isspace(gtk_text_iter_get_char(&end)) &&
               !word_char(gtk_text_iter_get_char(&end)))
            gtk_text_iter_forward_char(&end);
    }
    if (gtk_text_iter_equal(&start, &end)) return FALSE;
    gtk_text_buffer_delete(buffer, &start, &end);
    return TRUE;
}

gboolean dev_edit_delete_word_backward(GtkTextBuffer *buffer)
{
    if (gtk_text_buffer_delete_selection(buffer, TRUE, TRUE)) return TRUE;
    GtkTextIter start, end;
    gtk_text_buffer_get_iter_at_mark(buffer, &end,
                                     gtk_text_buffer_get_insert(buffer));
    if (gtk_text_iter_is_start(&end)) return FALSE;
    start = end;
    if (word_char(char_before(&end))) {
        while (!gtk_text_iter_is_start(&start) &&
               word_char(char_before(&start)))
            gtk_text_iter_backward_char(&start);
    } else if (g_unichar_isspace(char_before(&start))) {
        while (!gtk_text_iter_is_start(&start) &&
               g_unichar_isspace(char_before(&start)))
            gtk_text_iter_backward_char(&start);
        while (!gtk_text_iter_is_start(&start) &&
               word_char(char_before(&start)))
            gtk_text_iter_backward_char(&start);
    } else {
        /* Ctrl+Backspace on punctuation removes the preceding punctuation
         * run, matching the forward-delete behavior. */
        while (!gtk_text_iter_is_start(&start) &&
               !g_unichar_isspace(char_before(&start)) &&
               !word_char(char_before(&start)))
            gtk_text_iter_backward_char(&start);
    }
    if (gtk_text_iter_equal(&start, &end)) return FALSE;
    gtk_text_buffer_delete(buffer, &start, &end);
    return TRUE;
}

void dev_edit_move_word(GtkTextBuffer *buffer, gint direction)
{
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(buffer, &it,
                                     gtk_text_buffer_get_insert(buffer));
    if (direction > 0) {
        if (!gtk_text_iter_is_end(&it) && word_char(gtk_text_iter_get_char(&it))) {
            while (!gtk_text_iter_is_end(&it) &&
                   word_char(gtk_text_iter_get_char(&it)))
                gtk_text_iter_forward_char(&it);
        } else {
            while (!gtk_text_iter_is_end(&it) &&
                   !word_char(gtk_text_iter_get_char(&it)))
                gtk_text_iter_forward_char(&it);
            while (!gtk_text_iter_is_end(&it) &&
                   word_char(gtk_text_iter_get_char(&it)))
                gtk_text_iter_forward_char(&it);
        }
    } else {
        if (!gtk_text_iter_is_start(&it) && word_char(char_before(&it))) {
            while (!gtk_text_iter_is_start(&it) && word_char(char_before(&it)))
                gtk_text_iter_backward_char(&it);
        } else {
            while (!gtk_text_iter_is_start(&it) && !word_char(char_before(&it)))
                gtk_text_iter_backward_char(&it);
            while (!gtk_text_iter_is_start(&it) && word_char(char_before(&it)))
                gtk_text_iter_backward_char(&it);
        }
    }
    gtk_text_buffer_place_cursor(buffer, &it);
}

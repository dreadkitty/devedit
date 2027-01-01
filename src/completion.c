#include "completion.h"

#include <string.h>

gboolean dev_completion_is_word_char(gunichar c)
{
    return c == '_' || g_unichar_isalnum(c);
}

gchar *dev_completion_prefix_at(GtkTextBuffer *buffer, const GtkTextIter *cursor)
{
    GtkTextIter start = *cursor;
    while (gtk_text_iter_backward_char(&start)) {
        if (!dev_completion_is_word_char(gtk_text_iter_get_char(&start))) {
            gtk_text_iter_forward_char(&start);
            break;
        }
    }
    GtkTextIter end = *cursor;
    return gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
}

static gint compare_words(gconstpointer a, gconstpointer b)
{
    return g_strcmp0(*(const gchar *const *)a, *(const gchar *const *)b);
}

static void collect_words(const gchar *text, const gchar *prefix,
                          const gchar *exclude_word, GHashTable *seen,
                          GPtrArray *words)
{
    gsize prefix_len = strlen(prefix);
    const gchar *p = text;
    while (*p != '\0') {
        if (!dev_completion_is_word_char(g_utf8_get_char(p))) {
            p = g_utf8_next_char(p);
            continue;
        }
        const gchar *word_start = p;
        while (*p != '\0' && dev_completion_is_word_char(g_utf8_get_char(p)))
            p = g_utf8_next_char(p);
        gchar *word = g_strndup(word_start, (gsize)(p - word_start));
        if (strlen(word) > prefix_len && g_str_has_prefix(word, prefix) &&
            g_strcmp0(word, exclude_word) != 0 &&
            !g_hash_table_contains(seen, word)) {
            g_hash_table_add(seen, word);
            g_ptr_array_add(words, word);
        } else {
            g_free(word);
        }
    }
}

gchar **dev_completion_candidates_multi(GtkTextBuffer *const *buffers,
                                        guint n_buffers,
                                        const gchar *prefix,
                                        const gchar *exclude_word)
{
    /* A missing buffer array is valid only when the requested count is zero.
     * A NULL prefix cannot match any word, so return the usual empty vector. */
    if (prefix == NULL || (buffers == NULL && n_buffers != 0))
        return g_new0(gchar *, 1);

    GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
    GPtrArray *words = g_ptr_array_new();
    for (guint i = 0; i < n_buffers; i++) {
        if (buffers[i] == NULL) continue;
        GtkTextIter start, end;
        gtk_text_buffer_get_bounds(buffers[i], &start, &end);
        gchar *text = gtk_text_buffer_get_text(buffers[i], &start, &end, FALSE);
        collect_words(text, prefix, exclude_word, seen, words);
        g_free(text);
    }
    g_hash_table_destroy(seen);
    g_ptr_array_sort(words, compare_words);
    g_ptr_array_add(words, NULL);
    return (gchar **)g_ptr_array_free(words, FALSE);
}

gchar **dev_completion_candidates(GtkTextBuffer *buffer, const gchar *prefix,
                                  const gchar *exclude_word)
{
    GtkTextBuffer *one[] = { buffer };
    return dev_completion_candidates_multi(one, 1, prefix, exclude_word);
}

void dev_completion_apply(GtkTextBuffer *buffer, const gchar *word)
{
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_mark(buffer, &cursor,
                                     gtk_text_buffer_get_insert(buffer));
    gchar *prefix = dev_completion_prefix_at(buffer, &cursor);
    GtkTextIter word_end = cursor;
    while (!gtk_text_iter_is_end(&word_end) &&
           dev_completion_is_word_char(gtk_text_iter_get_char(&word_end)))
        gtk_text_iter_forward_char(&word_end);
    gint line = gtk_text_iter_get_line(&cursor);
    gint start_offset = gtk_text_iter_get_line_offset(&cursor) -
                        (gint)g_utf8_strlen(prefix, -1);
    gint end_offset = gtk_text_iter_get_line_offset(&word_end);
    g_free(prefix);
    if (start_offset < 0) start_offset = 0;

    GtkTextIter start, end;
    gtk_text_buffer_begin_user_action(buffer);
    gtk_text_buffer_get_iter_at_line_offset(buffer, &start, line, start_offset);
    gtk_text_buffer_get_iter_at_line_offset(buffer, &end, line, end_offset);
    gtk_text_buffer_delete(buffer, &start, &end);

    gtk_text_buffer_get_iter_at_line_offset(buffer, &start, line, start_offset);
    gtk_text_buffer_insert(buffer, &start, word, -1);

    GtkTextIter new_cursor;
    gtk_text_buffer_get_iter_at_line_offset(buffer, &new_cursor, line,
        start_offset + (gint)g_utf8_strlen(word, -1));
    gtk_text_buffer_place_cursor(buffer, &new_cursor);
    gtk_text_buffer_end_user_action(buffer);
}

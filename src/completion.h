#ifndef DEVEDIT_COMPLETION_H
#define DEVEDIT_COMPLETION_H

#include <gtk/gtk.h>

/* Word characters for completion: letters, digits, and underscore. */
gboolean dev_completion_is_word_char(gunichar c);

/* Return the run of word characters immediately before cursor as an owned
 * string. Returns an empty string when no word character precedes the
 * cursor. The prefix never spans a line break. */
gchar *dev_completion_prefix_at(GtkTextBuffer *buffer, const GtkTextIter *cursor);

/* Return a newly allocated, NULL-terminated array of the unique words in
 * buffer that start with prefix and are longer than it, excluding the
 * current word when exclude_word is non-NULL. Results are sorted in
 * case-sensitive alphabetical order. The array's first entry is NULL when
 * nothing matches. Free with g_strfreev(). */
gchar **dev_completion_candidates(GtkTextBuffer *buffer, const gchar *prefix,
                                  const gchar *exclude_word);

/* Like dev_completion_candidates, but collects unique matching words
 * from several buffers at once, deduplicated across buffers and sorted
 * alphabetically. NULL buffers are skipped. Free with g_strfreev(). */
gchar **dev_completion_candidates_multi(GtkTextBuffer *const *buffers,
                                        guint n_buffers,
                                        const gchar *prefix,
                                        const gchar *exclude_word);

/* Replace the whole word at the cursor — the word characters before and
 * after it — with word, and leave the cursor at the end of the inserted
 * text. When no word character touches the cursor, word is inserted at the
 * cursor. The replacement is a single undoable user action. */
void dev_completion_apply(GtkTextBuffer *buffer, const gchar *word);

#endif

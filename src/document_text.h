#ifndef DEVEDIT_DOCUMENT_TEXT_H
#define DEVEDIT_DOCUMENT_TEXT_H

#include <glib.h>

/*
 * Return an owned copy of text with the requested save transforms applied.
 * The input uses LF line endings, as in the editor's text buffer.
 * A final newline is added only when the transformed text is nonempty.
 */
gchar *dev_document_transform_text(const gchar *text, gboolean trim_trailing,
                                  gboolean final_newline);

/* Count words (runs of non-whitespace characters) and total characters in
 * text. Either out value may be NULL. */
void dev_document_count(const gchar *text, gsize *words, gsize *chars);

#endif

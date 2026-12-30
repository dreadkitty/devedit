#include "document_text.h"

#include <string.h>

gchar *dev_document_transform_text(const gchar *text, gboolean trim_trailing,
                                  gboolean final_newline)
{
    g_return_val_if_fail(text != NULL, NULL);
    if (!trim_trailing && !final_newline) return g_strdup(text);

    GString *result = g_string_new(NULL);
    const gchar *line = text;
    for (;;) {
        const gchar *newline = strchr(line, '\n');
        gsize len = newline != NULL ? (gsize)(newline - line) : strlen(line);
        gsize keep = len;
        if (trim_trailing) {
            while (keep > 0 && (line[keep - 1] == ' ' || line[keep - 1] == '\t'))
                --keep;
        }
        g_string_append_len(result, line, (gssize)keep);
        if (newline == NULL) break;
        g_string_append_c(result, '\n');
        line = newline + 1;
    }
    if (final_newline && result->len > 0 && result->str[result->len - 1] != '\n')
        g_string_append_c(result, '\n');
    return g_string_free(result, FALSE);
}

void dev_document_count(const gchar *text, gsize *words, gsize *chars)
{
    g_return_if_fail(text != NULL);
    gsize w = 0, c = 0;
    gboolean in_word = FALSE;
    const gchar *p = text;
    while (*p != '\0') {
        gunichar ch = g_utf8_get_char(p);
        c++;
        if (g_unichar_isspace(ch)) {
            in_word = FALSE;
        } else if (!in_word) {
            w++;
            in_word = TRUE;
        }
        p = g_utf8_next_char(p);
    }
    if (words != NULL) *words = w;
    if (chars != NULL) *chars = c;
}

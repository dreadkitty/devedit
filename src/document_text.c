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

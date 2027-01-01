/* DevEdit rainbow bracket scanning. Walks the text once, tracking
 * strings, language-specific comments, and bracket nesting depth.
 * Offsets are counted in characters so multibyte text stays aligned. */

#include "rainbow.h"

#include <string.h>

static gboolean marker_at(const gchar *p, const gchar *end,
                          const gchar *marker, gsize marker_len)
{
    return marker != NULL && marker_len > 0 &&
           (gsize)(end - p) >= marker_len &&
           memcmp(p, marker, marker_len) == 0;
}

GArray *rainbow_scan_with_comments(const gchar *text, gssize len,
                                   const gchar *line_comment,
                                   const gchar *block_start,
                                   const gchar *block_end)
{
    GArray *out = g_array_new(FALSE, FALSE, sizeof(RainbowBracket));
    if (text == NULL) return out;
    if (len < 0) len = (gssize)strlen(text);

    const gsize line_len = line_comment != NULL ? strlen(line_comment) : 0;
    const gsize block_start_len = block_start != NULL ? strlen(block_start) : 0;
    const gsize block_end_len = block_end != NULL ? strlen(block_end) : 0;
    const gint line_chars = line_len > 0 ? (gint)g_utf8_strlen(line_comment, -1) : 0;
    const gint block_start_chars = block_start_len > 0
        ? (gint)g_utf8_strlen(block_start, -1) : 0;
    const gint block_end_chars = block_end_len > 0
        ? (gint)g_utf8_strlen(block_end, -1) : 0;

    guint depth = 0;
    gunichar quote = 0;
    gboolean escape = FALSE;
    gboolean in_line_comment = FALSE;
    gboolean in_block_comment = FALSE;
    gint offset = 0;
    const gchar *p = text;
    const gchar *end = text + len;

    while (p < end) {
        if (in_line_comment) {
            gunichar ch = g_utf8_get_char(p);
            if (ch == '\n') in_line_comment = FALSE;
        } else if (in_block_comment) {
            if (marker_at(p, end, block_end, block_end_len)) {
                in_block_comment = FALSE;
                p += block_end_len;
                offset += block_end_chars;
                continue;
            }
        } else {
            gunichar ch = g_utf8_get_char(p);
            if (quote != 0) {
                if (escape) {
                    escape = FALSE;
                } else if (ch == '\\') {
                    escape = TRUE;
                } else if (ch == quote) {
                    quote = 0;
                }
            } else if (marker_at(p, end, line_comment, line_len)) {
                in_line_comment = TRUE;
                p += line_len;
                offset += line_chars;
                continue;
            } else if (marker_at(p, end, block_start, block_start_len)) {
                in_block_comment = TRUE;
                p += block_start_len;
                offset += block_start_chars;
                continue;
            } else if (ch == '\'' || ch == '"' || ch == '`') {
                quote = ch;
            } else if (ch == '(' || ch == '[' || ch == '{') {
                RainbowBracket b = { offset, depth, ch };
                g_array_append_val(out, b);
                depth++;
            } else if (ch == ')' || ch == ']' || ch == '}') {
                if (depth > 0) depth--;
                RainbowBracket b = { offset, depth, ch };
                g_array_append_val(out, b);
            }
        }

        offset++;
        p = g_utf8_next_char(p);
    }
    return out;
}

GArray *rainbow_scan(const gchar *text, gssize len)
{
    /* Preserve the original helper's C-style comment behavior for callers
     * that do not have a language definition available. */
    return rainbow_scan_with_comments(text, len, "//", "/*", "*/");
}

void rainbow_create_tags(GtkTextBuffer *buffer,
                         const gchar *const colors[RAINBOW_COLOR_COUNT])
{
    GtkTextTagTable *table = gtk_text_buffer_get_tag_table(buffer);
    for (guint i = 0; i < RAINBOW_COLOR_COUNT; i++) {
        g_autofree gchar *name = g_strdup_printf("rainbow-%u", i);
        if (gtk_text_tag_table_lookup(table, name) != NULL) continue;
        GtkTextTag *tag = gtk_text_tag_new(name);
        GdkRGBA c;
        if (gdk_rgba_parse(&c, colors[i]))
            /* GtkTextTag's "foreground-gdk" property is GdkColor, not
             * GdkRGBA; the write-only "foreground" string property
             * accepts CSS color strings and avoids the type confusion. */
            g_object_set(tag, "foreground", colors[i], NULL);
        /* The table assigns ascending priorities on add, so rainbow tags
         * added later overlay pre-existing tags. Priorities are table slot
         * indices; gtk_text_tag_set_priority() must never be used with an
         * arbitrary value here. */
        gtk_text_tag_table_add(table, tag);
        g_object_unref(tag);
    }
}

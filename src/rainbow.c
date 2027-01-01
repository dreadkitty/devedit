/* DevEdit rainbow bracket scanning. Walks the text once, tracking
 * strings, C-style line/block comments, and bracket nesting depth.
 * Offsets are counted in characters so multibyte text stays aligned. */

#include "rainbow.h"

#include <string.h>

GArray *rainbow_scan(const gchar *text, gssize len)
{
    GArray *out = g_array_new(FALSE, FALSE, sizeof(RainbowBracket));
    if (text == NULL) return out;
    if (len < 0) len = (gssize)strlen(text);

    guint depth = 0;
    gunichar quote = 0;
    gboolean escape = FALSE;
    gboolean line_comment = FALSE;
    gboolean block_comment = FALSE;
    gint offset = 0;
    const gchar *p = text;
    const gchar *end = text + len;

    while (p < end) {
        gunichar ch = g_utf8_get_char(p);
        const gchar *next = g_utf8_next_char(p);
        gunichar next_ch = next < end ? g_utf8_get_char(next) : 0;
        if (line_comment) {
            if (ch == '\n') line_comment = FALSE;
        } else if (block_comment) {
            if (ch == '*' && next < end && next_ch == '/') {
                block_comment = FALSE;
                p = next;
                offset++;
            }
        } else if (quote != 0) {
            if (escape) {
                escape = FALSE;
            } else if (ch == '\\') {
                escape = TRUE;
            } else if (ch == quote) {
                quote = 0;
            }
        } else if (ch == '/' && next < end && next_ch == '/') {
            line_comment = TRUE;
            p = next;
            offset++;
        } else if (ch == '/' && next < end && next_ch == '*') {
            block_comment = TRUE;
            p = next;
            offset++;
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
        offset++;
        p = g_utf8_next_char(p);
    }
    return out;
}

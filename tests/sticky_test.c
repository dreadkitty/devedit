/* Unit tests for sticky scroll context detection. Buffer-only, no
 * display needed. */

#include <gtk/gtk.h>

#include "sticky.h"

static gint failures = 0;

#define CHECK(cond, msg) G_STMT_START { \
    if (!(cond)) { g_printerr("  [FAIL] %s\n", msg); failures++; } \
} G_STMT_END

static GtkTextBuffer *make_buffer(const char *text)
{
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(buffer, text, -1);
    return buffer;
}

static void test_nested_scopes(void)
{
    GtkTextBuffer *b = make_buffer(
        "def foo():\n"       /* 0: indent 0 */
        "    x = 1\n"        /* 1: indent 4 */
        "    if x:\n"        /* 2: indent 4 */
        "        y = 2\n");  /* 3: indent 8 */
    CHECK(sticky_header_line(b, 3, 4, 100) == 2, "inner block header");
    CHECK(sticky_header_line(b, 2, 4, 100) == 0, "sibling lines skip up");
    CHECK(sticky_header_line(b, 1, 4, 100) == 0, "function header found");
    CHECK(sticky_header_line(b, 0, 4, 100) == -1, "top level has no header");
    g_object_unref(b);
}

static void test_blank_lines(void)
{
    GtkTextBuffer *b = make_buffer(
        "def foo():\n"   /* 0 */
        "\n"             /* 1: blank */
        "    x = 1\n");  /* 2 */
    CHECK(sticky_header_line(b, 2, 4, 100) == 0, "blank lines are skipped");
    g_object_unref(b);

    b = make_buffer("\n\n    x = 1\n");
    CHECK(sticky_header_line(b, 0, 4, 100) == -1,
          "leading blanks resolve reference below");
    g_object_unref(b);

    b = make_buffer("\n\n");
    CHECK(sticky_header_line(b, 0, 4, 100) == -1, "all blank buffer is safe");
    g_object_unref(b);
}

static void test_lookback_limit(void)
{
    GString *text = g_string_new("def foo():\n    if x:");
    for (guint i = 0; i < 20; i++)
        g_string_append(text, "\n        a = 1");
    GtkTextBuffer *b = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(b, text->str, -1);
    gint last = gtk_text_buffer_get_line_count(b) - 1;
    CHECK(sticky_header_line(b, last, 4, 100) == 1,
          "header within lookback");
    CHECK(sticky_header_line(b, last, 4, 5) == -1, "lookback limit respected");
    g_string_free(text, TRUE);
    g_object_unref(b);
}

static void test_tabs(void)
{
    GtkTextBuffer *b = make_buffer(
        "def foo():\n"     /* 0: indent 0 */
        "\tx = 1\n"        /* 1: tab = column 4 */
        "\t\tdeep = 2\n"); /* 2: two tabs = column 8 */
    CHECK(sticky_header_line(b, 2, 4, 100) == 1, "tab indent inner header");
    CHECK(sticky_header_line(b, 1, 4, 100) == 0, "tab indent outer header");
    g_object_unref(b);
}

static void test_bad_input(void)
{
    GtkTextBuffer *b = make_buffer("x = 1\n");
    CHECK(sticky_header_line(b, -1, 4, 100) == -1, "negative line rejected");
    CHECK(sticky_header_line(b, 99, 4, 100) == -1, "out of range rejected");
    CHECK(sticky_header_line(b, 0, 0, 100) == -1, "zero tab width rejected");
    g_object_unref(b);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    test_nested_scopes();
    test_blank_lines();
    test_lookback_limit();
    test_tabs();
    test_bad_input();
    if (failures == 0) g_print("sticky: all tests passed\n");
    return failures == 0 ? 0 : 1;
}

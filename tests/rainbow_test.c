/* Unit tests for rainbow bracket scanning. Pure logic, no display. */

#include <gtk/gtk.h>

#include <string.h>

#include "rainbow.h"

static gint failures = 0;

#define CHECK(cond, msg) G_STMT_START { \
    if (!(cond)) { g_printerr("  [FAIL] %s\n", msg); failures++; } \
} G_STMT_END

static void check_bracket(GArray *a, guint i, gint offset, guint depth,
                          gunichar ch, const char *msg)
{
    RainbowBracket *b = &g_array_index(a, RainbowBracket, i);
    CHECK(b->offset == offset && b->depth == depth && b->ch == ch, msg);
}

static void test_simple(void)
{
    GArray *a = rainbow_scan("()", -1);
    CHECK(a->len == 2, "pair produces two brackets");
    check_bracket(a, 0, 0, 0, '(', "open at depth 0");
    check_bracket(a, 1, 1, 0, ')', "close shares depth 0");
    g_array_unref(a);
}

static void test_nested(void)
{
    GArray *a = rainbow_scan("([{}])", -1);
    CHECK(a->len == 6, "nested scan count");
    check_bracket(a, 0, 0, 0, '(', "outer open");
    check_bracket(a, 1, 1, 1, '[', "middle open");
    check_bracket(a, 2, 2, 2, '{', "inner open");
    check_bracket(a, 3, 3, 2, '}', "inner close");
    check_bracket(a, 4, 4, 1, ']', "middle close");
    check_bracket(a, 5, 5, 0, ')', "outer close");
    g_array_unref(a);
}

static void test_offsets_and_text(void)
{
    GArray *a = rainbow_scan("(a[b]c)", -1);
    CHECK(a->len == 4, "scan with text count");
    check_bracket(a, 0, 0, 0, '(', "first offset");
    check_bracket(a, 1, 2, 1, '[', "middle offset");
    check_bracket(a, 2, 4, 1, ']', "middle close offset");
    check_bracket(a, 3, 6, 0, ')', "last offset");
    g_array_unref(a);
}

static void test_strings_skipped(void)
{
    GArray *a = rainbow_scan("\"(\"", -1);
    CHECK(a->len == 0, "bracket inside string ignored");
    g_array_unref(a);

    a = rainbow_scan("'it\\'s (x)'", -1);
    CHECK(a->len == 0, "escaped quote keeps string open");
    g_array_unref(a);

    a = rainbow_scan("`code (x)`", -1);
    CHECK(a->len == 0, "backtick string ignored");
    g_array_unref(a);

    a = rainbow_scan("\"a\" (b)", -1);
    CHECK(a->len == 2, "brackets after string still found");
    check_bracket(a, 0, 4, 0, '(', "offset after string");
    g_array_unref(a);
}

static void test_comments_skipped(void)
{
    GArray *a = rainbow_scan("// (ignored)\n(x)", -1);
    CHECK(a->len == 2, "line-comment brackets are ignored");
    check_bracket(a, 0, 13, 0, '(', "bracket after line comment");
    check_bracket(a, 1, 15, 0, ')', "close after line comment");
    g_array_unref(a);

    a = rainbow_scan("/* (ignored) */ [x]", -1);
    CHECK(a->len == 2, "block-comment brackets are ignored");
    check_bracket(a, 0, 16, 0, '[', "bracket after block comment");
    check_bracket(a, 1, 18, 0, ']', "close after block comment");
    g_array_unref(a);

    a = rainbow_scan("\"// not a comment (x)\" {}", -1);
    CHECK(a->len == 2, "comment markers inside strings are ignored");
    check_bracket(a, 0, 23, 0, '{', "brace after string");
    check_bracket(a, 1, 24, 0, '}', "closing brace after string");
    g_array_unref(a);
}


static void test_language_comments(void)
{
    const gchar *python = "# (ignored)\n(x)";
    GArray *a = rainbow_scan_with_comments(python, -1, "#", NULL, NULL);
    CHECK(a->len == 2, "hash line comments are skipped");
    check_bracket(a, 0, 12, 0, '(', "bracket after hash comment");
    check_bracket(a, 1, 14, 0, ')', "close after hash comment");
    g_array_unref(a);

    const gchar *sql = "-- (ignored)\n[x]";
    a = rainbow_scan_with_comments(sql, -1, "--", "/*", "*/");
    CHECK(a->len == 2, "SQL-style line comments are skipped");
    check_bracket(a, 0, 13, 0, '[', "bracket after SQL comment");
    check_bracket(a, 1, 15, 0, ']', "close after SQL comment");
    g_array_unref(a);

    const gchar *html = "<!-- (ignored) --> {x}";
    a = rainbow_scan_with_comments(html, -1, NULL, "<!--", "-->");
    CHECK(a->len == 2, "HTML block comments are skipped");
    const gchar *open = strchr(html, '{');
    const gchar *close = strchr(html, '}');
    check_bracket(a, 0, (gint)g_utf8_pointer_to_offset(html, open),
                  0, '{', "brace after HTML comment");
    check_bracket(a, 1, (gint)g_utf8_pointer_to_offset(html, close),
                  0, '}', "close after HTML comment");
    g_array_unref(a);

    const gchar *quoted = "\"# not a comment (x)\" {y}";
    a = rainbow_scan_with_comments(quoted, -1, "#", NULL, NULL);
    CHECK(a->len == 2, "comment marker inside a string is ignored");
    check_bracket(a, 0, 22, 0, '{', "brace after quoted hash");
    g_array_unref(a);

    /* C preprocessor directives begin with '#', but are not comments. */
    a = rainbow_scan_with_comments("#define VALUE(x) (x)\n", -1,
                                   "//", "/*", "*/");
    CHECK(a->len == 4, "C preprocessor syntax is not mistaken for a comment");
    g_array_unref(a);
}

static void test_unbalanced(void)
{
    GArray *a = rainbow_scan("(()", -1);
    CHECK(a->len == 3, "unbalanced scan count");
    check_bracket(a, 0, 0, 0, '(', "first open");
    check_bracket(a, 1, 1, 1, '(', "second open deeper");
    check_bracket(a, 2, 2, 1, ')', "close matches inner open");
    g_array_unref(a);

    a = rainbow_scan(")", -1);
    CHECK(a->len == 1, "lone close counted");
    check_bracket(a, 0, 0, 0, ')', "lone close depth zero");
    g_array_unref(a);
}

static void test_multibyte(void)
{
    GArray *a = rainbow_scan("é(x)", -1);
    CHECK(a->len == 2, "multibyte scan count");
    check_bracket(a, 0, 1, 0, '(', "offset counts characters");
    g_array_unref(a);
}

static void test_empty(void)
{
    GArray *a = rainbow_scan("", -1);
    CHECK(a->len == 0, "empty text");
    g_array_unref(a);
    a = rainbow_scan(NULL, -1);
    CHECK(a->len == 0, "NULL text");
    g_array_unref(a);
}

static guint critical_count = 0;

static void count_critical(const gchar *domain, GLogLevelFlags level,
                           const gchar *message, gpointer data)
{
    (void)domain; (void)level; (void)message; (void)data;
    critical_count++;
}

/* Regression test: tag creation must not call gtk_text_tag_set_priority()
 * with an arbitrary value — priorities are table slot indices, and any
 * invalid call logs a critical (once per tag per buffer in the app). */
static void test_create_tags_no_criticals(void)
{
    const gchar *colors[RAINBOW_COLOR_COUNT] = {
        "#e06c75", "#e5c07b", "#98c379", "#56b6c2", "#61afef", "#c678dd"
    };
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    GtkTextTagTable *table = gtk_text_buffer_get_tag_table(buffer);
    GtkTextTag *other = gtk_text_tag_new("other");
    gtk_text_tag_table_add(table, other);
    g_object_unref(other);
    const gint other_priority =
        gtk_text_tag_get_priority(gtk_text_tag_table_lookup(table, "other"));

    GLogFunc old_handler = g_log_set_default_handler(count_critical, NULL);
    critical_count = 0;
    rainbow_create_tags(buffer, colors);
    rainbow_create_tags(buffer, colors);
    g_log_set_default_handler(old_handler, NULL);
    CHECK(critical_count == 0, "tag creation logs no criticals");

    for (guint i = 0; i < RAINBOW_COLOR_COUNT; i++) {
        g_autofree gchar *name = g_strdup_printf("rainbow-%u", i);
        GtkTextTag *tag = gtk_text_tag_table_lookup(table, name);
        CHECK(tag != NULL, "rainbow tag exists in table");
        if (tag == NULL) continue;
        CHECK(gtk_text_tag_get_priority(tag) > other_priority,
              "rainbow tag overlays pre-existing tags");
        GtkTextTag *ref = gtk_text_tag_new("ref");
        g_object_set(ref, "foreground", colors[i], NULL);
        GdkColor *gc = NULL, *want = NULL;
        g_object_get(tag, "foreground-gdk", &gc, NULL);
        g_object_get(ref, "foreground-gdk", &want, NULL);
        CHECK(gc != NULL && want != NULL && gc->red == want->red &&
              gc->green == want->green && gc->blue == want->blue,
              "rainbow tag foreground matches theme");
        if (gc != NULL) g_free(gc);
        if (want != NULL) g_free(want);
        g_object_unref(ref);
    }
    g_object_unref(buffer);
}

int main(int argc, char **argv)
{
    gboolean have_display = gtk_init_check(&argc, &argv);
    test_simple();
    test_nested();
    test_offsets_and_text();
    test_strings_skipped();
    test_comments_skipped();
    test_language_comments();
    test_unbalanced();
    test_multibyte();
    test_empty();
    /* Tag properties need GDK types, which only register with a display. */
    if (have_display) test_create_tags_no_criticals();
    if (failures == 0) g_print("rainbow: all tests passed\n");
    return failures == 0 ? 0 : 1;
}

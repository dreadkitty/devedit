#include <gtk/gtk.h>

#include "edit_commands.h"

static gint failures = 0;

#define CHECK(cond, msg) G_STMT_START { \
    if (!(cond)) { g_printerr("  [FAIL] %s\n", msg); failures++; } \
} G_STMT_END

static GtkTextBuffer *make_buffer(const char *text)
{
    GtkTextBuffer *b = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(b, text, -1);
    return b;
}

static void place_cursor(GtkTextBuffer *b, gint line, gint column)
{
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_line(b, &it, line);
    gtk_text_iter_forward_chars(&it, column);
    gtk_text_buffer_place_cursor(b, &it);
}

static void place_cursor_eol(GtkTextBuffer *b, gint line)
{
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_line(b, &it, line);
    if (!gtk_text_iter_ends_line(&it))
        gtk_text_iter_forward_to_line_end(&it);
    gtk_text_buffer_place_cursor(b, &it);
}

static void select_lines(GtkTextBuffer *b, gint first, gint last)
{
    GtkTextIter s, e;
    gtk_text_buffer_get_iter_at_line(b, &s, first);
    gtk_text_buffer_get_iter_at_line(b, &e, last);
    if (!gtk_text_iter_ends_line(&e))
        gtk_text_iter_forward_to_line_end(&e);
    gtk_text_buffer_select_range(b, &s, &e);
}

static void expect_text(GtkTextBuffer *b, const char *expect, const char *msg)
{
    GtkTextIter s, e;
    gtk_text_buffer_get_bounds(b, &s, &e);
    g_autofree gchar *t = gtk_text_buffer_get_text(b, &s, &e, FALSE);
    if (g_strcmp0(t, expect) != 0) {
        g_printerr("  [FAIL] %s: expected [%s], got [%s]\n", msg, expect, t);
        failures++;
    }
}

static void test_kill_line(void)
{
    GtkTextBuffer *b = make_buffer("hello world\nsecond");
    place_cursor(b, 0, 5);
    CHECK(dev_edit_kill_line(b), "kill mid-line returns TRUE");
    expect_text(b, "hello\nsecond", "kill mid-line");
    g_object_unref(b);

    b = make_buffer("abc\ndef");
    place_cursor_eol(b, 0);
    CHECK(dev_edit_kill_line(b), "kill at EOL returns TRUE");
    expect_text(b, "abcdef", "kill at EOL joins lines");
    g_object_unref(b);

    b = make_buffer("abc");
    place_cursor_eol(b, 0);
    CHECK(!dev_edit_kill_line(b), "kill on last line returns FALSE");
    expect_text(b, "abc", "kill on last line is a no-op");
    g_object_unref(b);
}

static void test_join_lines(void)
{
    GtkTextBuffer *b = make_buffer("foo\n  bar\nbaz");
    place_cursor(b, 0, 0);
    CHECK(dev_edit_join_lines(b), "join current with next returns TRUE");
    expect_text(b, "foo bar\nbaz", "join current with next");
    g_object_unref(b);

    b = make_buffer("a  \n b\n  c  \nd");
    select_lines(b, 0, 2);
    CHECK(dev_edit_join_lines(b), "join selection returns TRUE");
    expect_text(b, "a b c\nd", "join selection");
    g_object_unref(b);

    b = make_buffer("a\n\nb");
    select_lines(b, 0, 2);
    CHECK(dev_edit_join_lines(b), "join with blank line returns TRUE");
    expect_text(b, "a b", "join skips blank lines");
    g_object_unref(b);

    b = make_buffer("abc");
    place_cursor(b, 0, 0);
    CHECK(!dev_edit_join_lines(b), "join on last line returns FALSE");
    expect_text(b, "abc", "join on last line is a no-op");
    g_object_unref(b);
}

static void test_trim_trailing(void)
{
    GtkTextBuffer *b = make_buffer("a  \nb\t\nc");
    CHECK(dev_edit_trim_trailing(b), "trim whole buffer returns TRUE");
    expect_text(b, "a\nb\nc", "trim whole buffer");
    g_object_unref(b);

    b = make_buffer("a  \nb  ");
    select_lines(b, 0, 0);
    CHECK(dev_edit_trim_trailing(b), "trim selection returns TRUE");
    expect_text(b, "a\nb  ", "trim only selected lines");
    g_object_unref(b);

    b = make_buffer("abc");
    CHECK(!dev_edit_trim_trailing(b), "trim clean buffer returns FALSE");
    expect_text(b, "abc", "trim clean buffer is a no-op");
    g_object_unref(b);
}

static void test_move_lines(void)
{
    GtkTextBuffer *b = make_buffer("one\ntwo\nthree");
    place_cursor(b, 1, 0);
    CHECK(dev_edit_move_lines(b, -1), "move up returns TRUE");
    expect_text(b, "two\none\nthree", "move line up");
    g_object_unref(b);

    b = make_buffer("one\ntwo\nthree");
    place_cursor(b, 0, 0);
    CHECK(dev_edit_move_lines(b, 1), "move down returns TRUE");
    expect_text(b, "two\none\nthree", "move line down");
    g_object_unref(b);

    b = make_buffer("one\ntwo");
    place_cursor(b, 0, 0);
    CHECK(!dev_edit_move_lines(b, -1), "move first line up returns FALSE");
    expect_text(b, "one\ntwo", "move first line up is a no-op");
    g_object_unref(b);
}

static void test_delete_lines(void)
{
    GtkTextBuffer *b = make_buffer("one\ntwo\nthree");
    place_cursor(b, 1, 0);
    CHECK(dev_edit_delete_lines(b), "delete line returns TRUE");
    expect_text(b, "one\nthree", "delete middle line");
    g_object_unref(b);

    b = make_buffer("one\ntwo\n");
    place_cursor(b, 2, 0);
    CHECK(dev_edit_delete_lines(b), "delete empty last line returns TRUE");
    expect_text(b, "one\ntwo", "delete empty last line");
    g_object_unref(b);
}

int main(int argc, char **argv)
{
    if (!gtk_init_check(&argc, &argv)) return 77;
    test_kill_line();
    test_join_lines();
    test_trim_trailing();
    test_move_lines();
    test_delete_lines();
    if (failures == 0) g_print("edit-commands: all tests passed\n");
    return failures == 0 ? 0 : 1;
}

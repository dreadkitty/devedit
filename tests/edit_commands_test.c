#include <gtk/gtk.h>

#include <string.h>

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

static void place_cursor_offset(GtkTextBuffer *b, gint offset)
{
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_offset(b, &it, offset);
    gtk_text_buffer_place_cursor(b, &it);
}

static void test_change_case(void)
{
    GtkTextBuffer *b = make_buffer("hello world");
    select_lines(b, 0, 0);
    CHECK(dev_edit_change_case(b, DEV_EDIT_CASE_UPPER), "uppercase returns TRUE");
    expect_text(b, "HELLO WORLD", "uppercase selection");
    g_object_unref(b);

    b = make_buffer("HeLLo");
    select_lines(b, 0, 0);
    CHECK(dev_edit_change_case(b, DEV_EDIT_CASE_LOWER), "lowercase returns TRUE");
    expect_text(b, "hello", "lowercase selection");
    g_object_unref(b);

    b = make_buffer("hello world foo");
    select_lines(b, 0, 0);
    CHECK(dev_edit_change_case(b, DEV_EDIT_CASE_TITLE), "title returns TRUE");
    expect_text(b, "Hello World Foo", "title case selection");
    g_object_unref(b);

    b = make_buffer("say hello!");
    place_cursor(b, 0, 6);
    CHECK(dev_edit_change_case(b, DEV_EDIT_CASE_UPPER), "uppercase word returns TRUE");
    expect_text(b, "say HELLO!", "uppercase current word only");
    g_object_unref(b);
}

static void test_sort_lines(void)
{
    GtkTextBuffer *b = make_buffer("banana\napple\ncherry");
    CHECK(dev_edit_sort_lines(b), "sort whole buffer returns TRUE");
    expect_text(b, "apple\nbanana\ncherry", "sort whole buffer");
    g_object_unref(b);

    b = make_buffer("delta\ncharlie\nalpha\nbravo\nomega");
    select_lines(b, 1, 3);
    CHECK(dev_edit_sort_lines(b), "sort selection returns TRUE");
    expect_text(b, "delta\nalpha\nbravo\ncharlie\nomega", "sort selection only");
    g_object_unref(b);

    b = make_buffer("banana\napple\n");
    CHECK(dev_edit_sort_lines(b), "sort with trailing newline returns TRUE");
    expect_text(b, "apple\nbanana\n", "sort keeps trailing newline");
    g_object_unref(b);

    b = make_buffer("only");
    CHECK(!dev_edit_sort_lines(b), "sort single line returns FALSE");
    expect_text(b, "only", "sort single line is a no-op");
    g_object_unref(b);
}

static void test_kill_line_backward(void)
{
    GtkTextBuffer *b = make_buffer("abc\ndef");
    place_cursor(b, 1, 3);
    CHECK(dev_edit_kill_line_backward(b), "kill backward returns TRUE");
    expect_text(b, "abc\n", "kill to start of line");
    g_object_unref(b);

    b = make_buffer("abc\ndef");
    place_cursor(b, 1, 0);
    CHECK(dev_edit_kill_line_backward(b), "kill backward at line start returns TRUE");
    expect_text(b, "abcdef", "kill backward at line start joins lines");
    g_object_unref(b);

    b = make_buffer("abc");
    place_cursor(b, 0, 0);
    CHECK(!dev_edit_kill_line_backward(b), "kill backward at buffer start returns FALSE");
    expect_text(b, "abc", "kill backward at buffer start is a no-op");
    g_object_unref(b);
}

static void test_match_bracket(void)
{
    const char *text = "f(a + (b * c))";
    GtkTextBuffer *b = make_buffer(text);
    gint outer_open = (gint)(strchr(text, '(') - text);
    gint inner_open = (gint)(strchr(text + outer_open + 1, '(') - text);
    gint last_close = (gint)(strrchr(text, ')') - text);
    gint inner_close = (gint)(strchr(text + inner_open + 1, ')') - text);
    GtkTextIter m;

    place_cursor_offset(b, outer_open);
    CHECK(dev_edit_find_matching_bracket(b, &m), "match outer open");
    CHECK(gtk_text_iter_get_offset(&m) == last_close, "outer open matches last close");

    place_cursor_offset(b, inner_open);
    CHECK(dev_edit_find_matching_bracket(b, &m), "match inner open");
    CHECK(gtk_text_iter_get_offset(&m) == inner_close, "inner open matches inner close");

    place_cursor_offset(b, last_close);
    CHECK(dev_edit_find_matching_bracket(b, &m), "match close bracket");
    CHECK(gtk_text_iter_get_offset(&m) == outer_open, "close matches outer open");
    g_object_unref(b);

    const char *strtext = "x(\"(ignored\") + (real)";
    b = make_buffer(strtext);
    gint real_open = (gint)(strrchr(strtext, '(') - strtext);
    gint real_close = (gint)(strrchr(strtext, ')') - strtext);
    place_cursor_offset(b, real_open);
    CHECK(dev_edit_find_matching_bracket(b, &m), "match with string present");
    CHECK(gtk_text_iter_get_offset(&m) == real_close, "string brackets ignored");
    g_object_unref(b);

    const char *ctext = "// ( ignored\nz(q)";
    b = make_buffer(ctext);
    gint q_open = (gint)(strrchr(ctext, '(') - ctext);
    gint q_close = (gint)(strrchr(ctext, ')') - ctext);
    place_cursor_offset(b, q_open);
    CHECK(dev_edit_find_matching_bracket(b, &m), "match with comment present");
    CHECK(gtk_text_iter_get_offset(&m) == q_close, "comment brackets ignored");
    g_object_unref(b);

    b = make_buffer("f(a)");
    place_cursor_offset(b, 2);
    CHECK(dev_edit_find_matching_bracket(b, &m), "match bracket before cursor");
    CHECK(gtk_text_iter_get_offset(&m) == 3, "bracket before cursor match");
    g_object_unref(b);

    b = make_buffer("(a]");
    place_cursor_offset(b, 0);
    CHECK(!dev_edit_find_matching_bracket(b, &m), "mismatched brackets return FALSE");
    g_object_unref(b);
}

static gint cursor_off(GtkTextBuffer *b)
{
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(b, &it, gtk_text_buffer_get_insert(b));
    return gtk_text_iter_get_offset(&it);
}

static void test_word_commands(void)
{
    GtkTextBuffer *b = make_buffer("foo bar baz");

    place_cursor_offset(b, 1);
    CHECK(dev_edit_delete_word_forward(b), "delete word forward inside word");
    expect_text(b, "f bar baz", "delete to end of current word");
    CHECK(cursor_off(b) == 1, "cursor stays at delete start");
    g_object_unref(b);

    b = make_buffer("foo bar baz");
    place_cursor_offset(b, 3);
    CHECK(dev_edit_delete_word_forward(b), "delete word forward at word end");
    expect_text(b, "foo baz", "delete whitespace and next word");
    g_object_unref(b);

    b = make_buffer("foo");
    place_cursor_offset(b, 3);
    CHECK(!dev_edit_delete_word_forward(b), "delete word forward at end is FALSE");
    expect_text(b, "foo", "delete word forward at end is a no-op");
    g_object_unref(b);

    b = make_buffer("foo...bar");
    place_cursor_offset(b, 3);
    CHECK(dev_edit_delete_word_forward(b), "delete word forward on punctuation");
    expect_text(b, "foobar", "forward delete removes punctuation run");
    g_object_unref(b);

    b = make_buffer("foo...bar");
    place_cursor_offset(b, 6);
    CHECK(dev_edit_delete_word_backward(b), "delete word backward on punctuation");
    expect_text(b, "foobar", "backward delete removes punctuation run");
    CHECK(cursor_off(b) == 3, "backward punctuation delete keeps cursor at run start");
    g_object_unref(b);

    b = make_buffer("foo bar");
    place_cursor_offset(b, 7);
    CHECK(dev_edit_delete_word_backward(b), "delete word backward inside word");
    expect_text(b, "foo ", "delete to start of current word");
    CHECK(cursor_off(b) == 4, "cursor at word start");
    g_object_unref(b);

    b = make_buffer("foo bar");
    place_cursor_offset(b, 4);
    CHECK(dev_edit_delete_word_backward(b), "delete word backward after space");
    expect_text(b, "bar", "delete whitespace and previous word");
    CHECK(cursor_off(b) == 0, "cursor at buffer start");
    g_object_unref(b);

    b = make_buffer("foo");
    place_cursor_offset(b, 0);
    CHECK(!dev_edit_delete_word_backward(b), "delete word backward at start is FALSE");
    g_object_unref(b);

    b = make_buffer("foo bar baz");
    GtkTextIter s, e;
    gtk_text_buffer_get_iter_at_offset(b, &s, 4);
    gtk_text_buffer_get_iter_at_offset(b, &e, 7);
    gtk_text_buffer_select_range(b, &s, &e);
    CHECK(dev_edit_delete_word_forward(b), "delete word forward deletes selection");
    expect_text(b, "foo  baz", "selection deleted");
    g_object_unref(b);

    b = make_buffer("foo bar baz");
    place_cursor_offset(b, 0);
    dev_edit_move_word(b, +1);
    CHECK(cursor_off(b) == 3, "move word right to end of current word");
    dev_edit_move_word(b, +1);
    CHECK(cursor_off(b) == 7, "move word right to end of next word");
    dev_edit_move_word(b, +1);
    CHECK(cursor_off(b) == 11, "move word right to end of buffer");
    dev_edit_move_word(b, +1);
    CHECK(cursor_off(b) == 11, "move word right at end stays");
    g_object_unref(b);

    b = make_buffer("foo bar baz");
    place_cursor_offset(b, 11);
    dev_edit_move_word(b, -1);
    CHECK(cursor_off(b) == 8, "move word left to start of current word");
    dev_edit_move_word(b, -1);
    CHECK(cursor_off(b) == 4, "move word left to start of previous word");
    dev_edit_move_word(b, -1);
    CHECK(cursor_off(b) == 0, "move word left to buffer start");
    dev_edit_move_word(b, -1);
    CHECK(cursor_off(b) == 0, "move word left at start stays");
    g_object_unref(b);
}

static void test_combining_marks_in_words(void)
{
    const gchar *decomposed = "cafe\314\201 next";
    GtkTextBuffer *b = make_buffer(decomposed);
    place_cursor_offset(b, 0);
    dev_edit_move_word(b, +1);
    CHECK(cursor_off(b) == 5,
          "forward word movement includes a combining accent");
    dev_edit_move_word(b, -1);
    CHECK(cursor_off(b) == 0,
          "backward word movement includes a combining accent");
    g_object_unref(b);

    /* Devanagari vowel sign AA is a Unicode spacing combining mark. */
    b = make_buffer("का next");
    place_cursor_offset(b, 0);
    dev_edit_move_word(b, +1);
    CHECK(cursor_off(b) == 2,
          "forward word movement includes a spacing combining mark");
    dev_edit_move_word(b, -1);
    CHECK(cursor_off(b) == 0,
          "backward word movement includes a spacing combining mark");
    g_object_unref(b);

    b = make_buffer(decomposed);
    place_cursor_offset(b, 2);
    CHECK(dev_edit_delete_word_forward(b),
          "forward word delete handles decomposed accents");
    expect_text(b, "ca next", "forward delete keeps combining marks with their word");
    g_object_unref(b);

    b = make_buffer(decomposed);
    place_cursor_offset(b, 5);
    CHECK(dev_edit_delete_word_backward(b),
          "backward word delete handles decomposed accents");
    expect_text(b, " next", "backward delete keeps combining marks with their word");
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
    test_change_case();
    test_sort_lines();
    test_kill_line_backward();
    test_match_bracket();
    test_word_commands();
    test_combining_marks_in_words();
    if (failures == 0) g_print("edit-commands: all tests passed\n");
    return failures == 0 ? 0 : 1;
}

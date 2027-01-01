#include <gtk/gtk.h>

#include <string.h>

#include "completion.h"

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

static void place_cursor_offset(GtkTextBuffer *b, gint offset)
{
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_offset(b, &it, offset);
    gtk_text_buffer_place_cursor(b, &it);
}

static gint cursor_offset(GtkTextBuffer *b)
{
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(b, &it, gtk_text_buffer_get_insert(b));
    return gtk_text_iter_get_offset(&it);
}

static gchar *buffer_text(GtkTextBuffer *b)
{
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(b, &start, &end);
    return gtk_text_buffer_get_text(b, &start, &end, FALSE);
}

static void test_word_char(void)
{
    CHECK(dev_completion_is_word_char('a'), "lowercase letter is word char");
    CHECK(dev_completion_is_word_char('Z'), "uppercase letter is word char");
    CHECK(dev_completion_is_word_char('5'), "digit is word char");
    CHECK(dev_completion_is_word_char('_'), "underscore is word char");
    CHECK(!dev_completion_is_word_char(' '), "space is not word char");
    CHECK(!dev_completion_is_word_char('-'), "dash is not word char");
    CHECK(!dev_completion_is_word_char('.'), "dot is not word char");
}

static void test_prefix_at(void)
{
    GtkTextBuffer *b = make_buffer("hello world");
    GtkTextIter it;

    gtk_text_buffer_get_iter_at_offset(b, &it, 11);
    gchar *p = dev_completion_prefix_at(b, &it);
    CHECK(strcmp(p, "world") == 0, "prefix at end of word");
    g_free(p);

    gtk_text_buffer_get_iter_at_offset(b, &it, 5);
    p = dev_completion_prefix_at(b, &it);
    CHECK(strcmp(p, "hello") == 0, "prefix at end of first word");
    g_free(p);

    gtk_text_buffer_get_iter_at_offset(b, &it, 9);
    p = dev_completion_prefix_at(b, &it);
    CHECK(strcmp(p, "wor") == 0, "prefix mid-word");
    g_free(p);

    gtk_text_buffer_get_iter_at_offset(b, &it, 6);
    p = dev_completion_prefix_at(b, &it);
    CHECK(strcmp(p, "") == 0, "no prefix after space");
    g_free(p);

    gtk_text_buffer_get_iter_at_offset(b, &it, 0);
    p = dev_completion_prefix_at(b, &it);
    CHECK(strcmp(p, "") == 0, "no prefix at buffer start");
    g_free(p);

    g_object_unref(b);

    b = make_buffer("foo_bar9 baz");
    gtk_text_buffer_get_iter_at_offset(b, &it, 8);
    p = dev_completion_prefix_at(b, &it);
    CHECK(strcmp(p, "foo_bar9") == 0, "underscore and digit in prefix");
    g_free(p);
    g_object_unref(b);
}

static void test_candidates(void)
{
    GtkTextBuffer *b = make_buffer("alpha alphabet alpha beta alphabet gamma");

    gchar **c = dev_completion_candidates(b, "alpha", NULL);
    CHECK(c != NULL && c[0] != NULL && c[1] == NULL, "one candidate for alpha");
    CHECK(c[0] != NULL && strcmp(c[0], "alphabet") == 0, "exact word excluded");
    g_strfreev(c);

    c = dev_completion_candidates(b, "alp", NULL);
    CHECK(c != NULL && c[0] != NULL && c[1] != NULL && c[2] == NULL,
          "two candidates for alp");
    CHECK(c[0] != NULL && strcmp(c[0], "alpha") == 0, "sorted first alpha");
    CHECK(c[1] != NULL && strcmp(c[1], "alphabet") == 0, "sorted second alphabet");
    g_strfreev(c);

    c = dev_completion_candidates(b, "b", NULL);
    CHECK(c != NULL && c[0] != NULL && strcmp(c[0], "beta") == 0 && c[1] == NULL,
          "single b candidate");
    g_strfreev(c);

    c = dev_completion_candidates(b, "z", NULL);
    CHECK(c != NULL && c[0] == NULL, "no candidates gives empty array");
    g_strfreev(c);

    c = dev_completion_candidates(b, "", NULL);
    CHECK(c != NULL && c[0] != NULL && c[1] != NULL && c[2] != NULL && c[3] != NULL &&
          c[4] == NULL, "empty prefix lists all unique words");
    CHECK(strcmp(c[0], "alpha") == 0 && strcmp(c[1], "alphabet") == 0 &&
          strcmp(c[2], "beta") == 0 && strcmp(c[3], "gamma") == 0,
          "empty prefix results sorted and deduplicated");
    g_strfreev(c);

    g_object_unref(b);

    b = make_buffer("foobar foobar FOOBAR foo");
    c = dev_completion_candidates(b, "foo", NULL);
    CHECK(c != NULL && c[0] != NULL && strcmp(c[0], "foobar") == 0 && c[1] == NULL,
          "case-sensitive prefix and dedup");
    g_strfreev(c);

    b = make_buffer("foobar foobaz foo");
    c = dev_completion_candidates(b, "foo", "foobar");
    CHECK(c != NULL && c[0] != NULL && strcmp(c[0], "foobaz") == 0 &&
          c[1] == NULL, "exclude the word currently under the cursor");
    g_strfreev(c);
    g_object_unref(b);
}

static guint begin_user_action_count;
static guint end_user_action_count;

static void count_begin_user_action(GtkTextBuffer *buffer, gpointer data)
{
    (void)buffer; (void)data;
    begin_user_action_count++;
}

static void count_end_user_action(GtkTextBuffer *buffer, gpointer data)
{
    (void)buffer; (void)data;
    end_user_action_count++;
}

static void test_apply(void)
{
    GtkTextBuffer *b = make_buffer("foo ba");
    begin_user_action_count = 0;
    end_user_action_count = 0;
    g_signal_connect(b, "begin-user-action",
                     G_CALLBACK(count_begin_user_action), NULL);
    g_signal_connect(b, "end-user-action",
                     G_CALLBACK(count_end_user_action), NULL);
    place_cursor_offset(b, 6);
    dev_completion_apply(b, "bar");
    CHECK(begin_user_action_count == 1 && end_user_action_count == 1,
          "completion replacement is one undoable user action");
    gchar *t = buffer_text(b);
    CHECK(strcmp(t, "foo bar") == 0, "apply replaces prefix");
    g_free(t);
    CHECK(cursor_offset(b) == 7, "cursor lands after inserted word");
    g_object_unref(b);

    b = make_buffer("foo ");
    place_cursor_offset(b, 4);
    dev_completion_apply(b, "bar");
    t = buffer_text(b);
    CHECK(strcmp(t, "foo bar") == 0, "apply inserts at cursor without prefix");
    g_free(t);
    CHECK(cursor_offset(b) == 7, "cursor after insert without prefix");
    g_object_unref(b);

    b = make_buffer("foobar");
    place_cursor_offset(b, 3);
    dev_completion_apply(b, "x");
    t = buffer_text(b);
    CHECK(strcmp(t, "x") == 0, "apply replaces the whole word mid-word");
    g_free(t);
    CHECK(cursor_offset(b) == 1, "cursor after short replacement");
    g_object_unref(b);

    b = make_buffer("say foobar now");
    place_cursor_offset(b, 7);
    dev_completion_apply(b, "foobaz");
    t = buffer_text(b);
    CHECK(strcmp(t, "say foobaz now") == 0, "mid-word apply drops the old suffix");
    g_free(t);
    CHECK(cursor_offset(b) == 10, "cursor after mid-word replacement");
    g_object_unref(b);

    b = make_buffer("one two\nthree tw");
    place_cursor_offset(b, 16);
    dev_completion_apply(b, "wood");
    t = buffer_text(b);
    CHECK(strcmp(t, "one two\nthree wood") == 0, "apply works on later line");
    g_free(t);
    g_object_unref(b);
}

static void test_candidates_multi(void)
{
    GtkTextBuffer *a = make_buffer("alpha alphabet alpine\nbeta");
    GtkTextBuffer *b = make_buffer("alpine atlas\nalpha beta");
    GtkTextBuffer *dirs[] = { a, b };

    gchar **c = dev_completion_candidates_multi(dirs, 2, "alp", NULL);
    CHECK(g_strv_length(c) == 3, "words deduplicated across buffers");
    CHECK(strcmp(c[0], "alpha") == 0 && strcmp(c[1], "alphabet") == 0 &&
          strcmp(c[2], "alpine") == 0, "merged candidates sorted");
    g_strfreev(c);

    c = dev_completion_candidates_multi(dirs, 2, "at", NULL);
    CHECK(g_strv_length(c) == 1 && strcmp(c[0], "atlas") == 0,
          "prefix filter applies across buffers");
    g_strfreev(c);

    c = dev_completion_candidates_multi(dirs, 2, "alp", "alpha");
    CHECK(g_strv_length(c) == 2 && strcmp(c[0], "alphabet") == 0 &&
          strcmp(c[1], "alpine") == 0, "excluded word applies across buffers");
    g_strfreev(c);

    gchar **single = dev_completion_candidates(a, "alp", NULL);
    gchar **multi = dev_completion_candidates_multi(dirs, 1, "alp", NULL);
    CHECK(g_strv_length(single) == g_strv_length(multi),
          "single buffer matches multi with one buffer");
    g_strfreev(single);
    g_strfreev(multi);

    GtkTextBuffer *with_null[] = { NULL, b };
    c = dev_completion_candidates_multi(with_null, 2, "alp", NULL);
    CHECK(g_strv_length(c) == 2, "NULL buffers are skipped");
    g_strfreev(c);

    c = dev_completion_candidates_multi(NULL, 0, "alp", NULL);
    CHECK(c != NULL && c[0] == NULL, "NULL array with zero buffers is empty");
    g_strfreev(c);

    c = dev_completion_candidates_multi(NULL, 1, "alp", NULL);
    CHECK(c != NULL && c[0] == NULL, "NULL array with nonzero count is safe");
    g_strfreev(c);

    c = dev_completion_candidates_multi(dirs, 2, NULL, NULL);
    CHECK(c != NULL && c[0] == NULL, "NULL prefix produces no candidates");
    g_strfreev(c);

    g_object_unref(a);
    g_object_unref(b);
}

int main(int argc, char **argv)
{
    if (!gtk_init_check(&argc, &argv)) return 77;
    test_word_char();
    test_prefix_at();
    test_candidates();
    test_candidates_multi();
    test_apply();
    if (failures == 0) g_print("completion: all tests passed\n");
    return failures == 0 ? 0 : 1;
}

#include <gtk/gtk.h>

#include "bookmarks.h"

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

static void place_cursor_line(GtkTextBuffer *b, gint line)
{
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_line(b, &it, line);
    gtk_text_buffer_place_cursor(b, &it);
}

static gint cursor_line(GtkTextBuffer *b)
{
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(b, &it, gtk_text_buffer_get_insert(b));
    return gtk_text_iter_get_line(&it);
}

static void test_toggle(void)
{
    GtkTextBuffer *b = make_buffer("a\nb\nc\nd");
    DevBookmarks *bs = dev_bookmarks_new(b);
    place_cursor_line(b, 1);
    CHECK(dev_bookmarks_toggle(bs), "toggle adds bookmark");
    CHECK(dev_bookmarks_count(bs) == 1, "one bookmark");
    CHECK(!dev_bookmarks_toggle(bs), "toggle again removes bookmark");
    CHECK(dev_bookmarks_count(bs) == 0, "no bookmarks after toggle off");
    dev_bookmarks_free(bs);
    g_object_unref(b);
}

static void test_navigation(void)
{
    GtkTextBuffer *b = make_buffer("a\nb\nc\nd");
    DevBookmarks *bs = dev_bookmarks_new(b);
    place_cursor_line(b, 0);
    dev_bookmarks_toggle(bs);
    place_cursor_line(b, 2);
    dev_bookmarks_toggle(bs);
    CHECK(dev_bookmarks_count(bs) == 2, "two bookmarks");

    place_cursor_line(b, 0);
    CHECK(dev_bookmarks_next(bs, TRUE), "next from first bookmark line");
    CHECK(cursor_line(b) == 2, "next moves to second bookmark");
    CHECK(dev_bookmarks_next(bs, TRUE), "next wraps around");
    CHECK(cursor_line(b) == 0, "next wraps to first bookmark");
    CHECK(dev_bookmarks_next(bs, FALSE), "previous wraps around");
    CHECK(cursor_line(b) == 2, "previous wraps to last bookmark");
    CHECK(dev_bookmarks_next(bs, FALSE), "previous moves back");
    CHECK(cursor_line(b) == 0, "previous moves to first bookmark");

    GArray *lines = g_array_new(FALSE, FALSE, sizeof(gint));
    dev_bookmarks_lines(bs, lines);
    CHECK(lines->len == 2, "lines count");
    CHECK(g_array_index(lines, gint, 0) == 1, "first bookmark line is 1-based 1");
    CHECK(g_array_index(lines, gint, 1) == 3, "second bookmark line is 1-based 3");
    g_array_free(lines, TRUE);

    dev_bookmarks_clear(bs);
    CHECK(dev_bookmarks_count(bs) == 0, "clear removes all bookmarks");
    CHECK(!dev_bookmarks_next(bs, TRUE), "next with no bookmarks returns FALSE");
    dev_bookmarks_free(bs);
    g_object_unref(b);
}

static void test_marks_track_edits(void)
{
    GtkTextBuffer *b = make_buffer("a\nb\nc");
    DevBookmarks *bs = dev_bookmarks_new(b);
    place_cursor_line(b, 2);
    dev_bookmarks_toggle(bs);

    GtkTextIter start;
    gtk_text_buffer_get_iter_at_line(b, &start, 0);
    gtk_text_buffer_insert(b, &start, "new line\n", -1);

    GArray *lines = g_array_new(FALSE, FALSE, sizeof(gint));
    dev_bookmarks_lines(bs, lines);
    CHECK(lines->len == 1, "one bookmark after edit");
    CHECK(g_array_index(lines, gint, 0) == 4, "bookmark follows inserted line");
    g_array_free(lines, TRUE);
    dev_bookmarks_free(bs);
    g_object_unref(b);
}


static void test_bookmark_stays_with_line_when_split_at_start(void)
{
    GtkTextBuffer *b = make_buffer("a\\nb\\nc");
    DevBookmarks *bs = dev_bookmarks_new(b);
    place_cursor_line(b, 1);
    dev_bookmarks_toggle(bs);

    GtkTextIter start;
    gtk_text_buffer_get_iter_at_line(b, &start, 1);
    gtk_text_buffer_insert(b, &start, "inserted\\n", -1);

    GArray *lines = g_array_new(FALSE, FALSE, sizeof(gint));
    dev_bookmarks_lines(bs, lines);
    CHECK(lines->len == 1, "one bookmark after splitting bookmarked line");
    CHECK(g_array_index(lines, gint, 0) == 3,
          "bookmark follows original line when text is inserted at its start");
    g_array_free(lines, TRUE);
    dev_bookmarks_free(bs);
    g_object_unref(b);
}

int main(int argc, char **argv)
{
    if (!gtk_init_check(&argc, &argv)) return 77;
    test_toggle();
    test_navigation();
    test_marks_track_edits();
    test_bookmark_stays_with_line_when_split_at_start();
    if (failures == 0) g_print("bookmarks: all tests passed\n");
    return failures == 0 ? 0 : 1;
}

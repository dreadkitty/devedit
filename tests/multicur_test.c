/* Unit tests for the multi-cursor model. Buffer-only, no display
 * needed. */

#include <gtk/gtk.h>

#include <string.h>

#include "multicur.h"

static gint failures = 0;

#define CHECK(cond, msg) G_STMT_START { \
    if (!(cond)) { g_printerr("  [FAIL] %s\n", msg); failures++; } \
} G_STMT_END

static void buffer_text(GtkTextBuffer *buffer, gchar **out)
{
    GtkTextIter s, e;
    gtk_text_buffer_get_bounds(buffer, &s, &e);
    *out = gtk_text_buffer_get_text(buffer, &s, &e, TRUE);
}

static void mark_pos(GtkTextBuffer *buffer, GtkTextMark *mark,
                     gint *line, guint *col)
{
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(buffer, &it, mark);
    *line = gtk_text_iter_get_line(&it);
    GtkTextIter start;
    gtk_text_buffer_get_iter_at_line(buffer, &start, *line);
    *col = 0;
    while (gtk_text_iter_compare(&start, &it) < 0) {
        if (!gtk_text_iter_forward_char(&start)) break;
        (*col)++;
    }
}

static void test_toggle_and_clear(void)
{
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(buffer, "ab\ncd\n", -1);
    MultiCur *mc = multicur_new(buffer);
    CHECK(multicur_count(mc) == 0, "starts empty");

    multicur_toggle_at(mc, 0, 1);
    multicur_toggle_at(mc, 1, 1);
    CHECK(multicur_count(mc) == 2, "two cursors added");

    multicur_toggle_at(mc, 0, 1);
    CHECK(multicur_count(mc) == 1, "toggling a cursor removes it");

    multicur_toggle_at(mc, 0, 2);
    CHECK(multicur_count(mc) == 2, "toggle near cursor adds on free line");
    multicur_toggle_at(mc, 0, 1);
    CHECK(multicur_count(mc) == 1, "toggle within one column removes");

    multicur_clear(mc);
    CHECK(multicur_count(mc) == 0, "clear removes all cursors");
    multicur_free(mc);
    g_object_unref(buffer);
}

static void test_remove_at(void)
{
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(buffer, "ab\ncd", -1);
    MultiCur *mc = multicur_new(buffer);
    GtkTextIter primary;
    gtk_text_buffer_get_iter_at_line_offset(buffer, &primary, 0, 1);
    gtk_text_buffer_place_cursor(buffer, &primary);
    multicur_toggle_at(mc, 0, 1);
    CHECK(multicur_count(mc) == 0, "primary cursor position is not duplicated");
    gtk_text_buffer_insert_at_cursor(buffer, "X", -1);
    g_autofree gchar *text = NULL;
    buffer_text(buffer, &text);
    CHECK(g_strcmp0(text, "aXb\ncd") == 0,
          "typing at the primary position inserts only once");
    g_clear_pointer(&text, g_free);

    multicur_toggle_at(mc, 0, 0);
    multicur_toggle_at(mc, 1, 1);

    CHECK(multicur_remove_at(mc, 0, 0), "remove exact cursor position");
    CHECK(multicur_count(mc) == 1, "remove exactly one cursor");
    CHECK(!multicur_remove_at(mc, 0, 0), "removing an absent cursor is harmless");
    CHECK(multicur_count(mc) == 1, "absent cursor does not change count");

    multicur_free(mc);
    g_object_unref(buffer);
}

static void test_insert_text(void)
{
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(buffer, "ab\ncd\n", -1);
    MultiCur *mc = multicur_new(buffer);
    multicur_toggle_at(mc, 0, 1);
    multicur_toggle_at(mc, 1, 1);

    CHECK(multicur_insert_text(mc, "X"), "insert applies");
    g_autofree gchar *text = NULL;
    buffer_text(buffer, &text);
    CHECK(g_strcmp0(text, "aXb\ncXd\n") == 0, "text inserted at both cursors");

    CHECK(multicur_insert_text(mc, "Y"), "second insert applies");
    g_free(text);
    buffer_text(buffer, &text);
    CHECK(g_strcmp0(text, "aXYb\ncXYd\n") == 0,
          "cursors advanced past inserted text");

    gint line;
    guint col;
    mark_pos(buffer, multicur_mark_at(mc, 0), &line, &col);
    CHECK(line == 0 && col == 3, "first cursor position after inserts");
    multicur_free(mc);
    g_object_unref(buffer);
}

static void test_backspace_and_join(void)
{
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(buffer, "ab\ncd\n", -1);
    MultiCur *mc = multicur_new(buffer);
    multicur_toggle_at(mc, 0, 1);
    multicur_toggle_at(mc, 1, 1);

    CHECK(multicur_backspace(mc), "backspace applies");
    g_autofree gchar *text = NULL;
    buffer_text(buffer, &text);
    CHECK(g_strcmp0(text, "b\nd\n") == 0, "character before each cursor removed");

    CHECK(multicur_backspace(mc), "second backspace applies");
    g_free(text);
    buffer_text(buffer, &text);
    CHECK(g_strcmp0(text, "bd\n") == 0,
          "backspace at line start joins lines, buffer start is safe");
    multicur_free(mc);
    g_object_unref(buffer);
}

static void test_delete_forward_join(void)
{
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(buffer, "ab\ncd", -1);
    MultiCur *mc = multicur_new(buffer);
    multicur_toggle_at(mc, 0, 2);
    CHECK(multicur_delete_forward(mc), "delete forward applies");
    g_autofree gchar *text = NULL;
    buffer_text(buffer, &text);
    CHECK(g_strcmp0(text, "abcd") == 0, "delete at line end joins lines");
    multicur_free(mc);
    g_object_unref(buffer);
}

static void test_move(void)
{
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(buffer, "ab\ncd\n", -1);
    MultiCur *mc = multicur_new(buffer);
    multicur_toggle_at(mc, 0, 1);
    multicur_toggle_at(mc, 1, 1);

    CHECK(multicur_move(mc, MC_DOWN), "move down applies");
    gint line;
    guint col;
    mark_pos(buffer, multicur_mark_at(mc, 0), &line, &col);
    CHECK(line == 1 && col == 1, "first cursor moved down");
    mark_pos(buffer, multicur_mark_at(mc, 1), &line, &col);
    CHECK(line == 2 && col == 0, "second cursor clamps to empty last line");

    CHECK(multicur_move(mc, MC_UP), "move up applies");
    mark_pos(buffer, multicur_mark_at(mc, 0), &line, &col);
    CHECK(line == 0 && col == 1, "first cursor moved back up");
    mark_pos(buffer, multicur_mark_at(mc, 1), &line, &col);
    CHECK(line == 1 && col == 0, "second cursor keeps clamped column");

    CHECK(multicur_move(mc, MC_RIGHT), "move right applies");
    mark_pos(buffer, multicur_mark_at(mc, 0), &line, &col);
    CHECK(line == 0 && col == 2, "cursor moved right");
    CHECK(multicur_move(mc, MC_LEFT), "move left applies");
    mark_pos(buffer, multicur_mark_at(mc, 0), &line, &col);
    CHECK(line == 0 && col == 1, "cursor moved left");
    multicur_free(mc);
    g_object_unref(buffer);
}

static void test_collapsed_cursors_are_deduplicated(void)
{
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(buffer, "ab", -1);
    MultiCur *mc = multicur_new(buffer);
    GtkTextIter primary;
    gtk_text_buffer_get_iter_at_line_offset(buffer, &primary, 0, 1);
    gtk_text_buffer_place_cursor(buffer, &primary);
    multicur_toggle_at(mc, 0, 0);
    multicur_toggle_at(mc, 0, 2);
    CHECK(multicur_count(mc) == 2, "separated cursors are retained");

    CHECK(multicur_backspace(mc), "first backspace applies");
    CHECK(multicur_backspace(mc), "second backspace applies");
    CHECK(multicur_count(mc) == 1,
          "cursors that converge after deletion are deduplicated");

    CHECK(multicur_insert_text(mc, "X"), "insert after deduplication applies");
    g_autofree gchar *text = NULL;
    buffer_text(buffer, &text);
    CHECK(g_strcmp0(text, "X") == 0,
          "converged cursor inserts only one copy of text");

    multicur_free(mc);
    g_object_unref(buffer);
}

static void test_multibyte(void)
{
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(buffer, "héllo\n", -1);
    MultiCur *mc = multicur_new(buffer);
    multicur_toggle_at(mc, 0, 1);
    CHECK(multicur_insert_text(mc, "X"), "multibyte insert applies");
    CHECK(multicur_insert_text(mc, "Y"), "second multibyte insert applies");
    g_autofree gchar *text = NULL;
    buffer_text(buffer, &text);
    CHECK(g_strcmp0(text, "hXYéllo\n") == 0,
          "cursor advance counts characters not bytes");
    multicur_free(mc);
    g_object_unref(buffer);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    test_toggle_and_clear();
    test_remove_at();
    test_insert_text();
    test_backspace_and_join();
    test_delete_forward_join();
    test_move();
    test_collapsed_cursors_are_deduplicated();
    test_multibyte();
    if (failures == 0) g_print("multicur: all tests passed\n");
    return failures == 0 ? 0 : 1;
}

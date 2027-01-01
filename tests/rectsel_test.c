/* Unit tests for the rectangular selection logic. These exercise
 * GtkTextBuffer only and need no display, so they run everywhere. */

#include <gtk/gtk.h>

#include <string.h>

#include "rectsel.h"

static gint failures = 0;

#define CHECK(cond, msg) G_STMT_START { \
    if (!(cond)) { g_printerr("  [FAIL] %s\n", msg); failures++; } \
} G_STMT_END

static void test_normalize(void)
{
    gint top, bottom;
    guint left, right;

    rect_normalize((RectPos){ 2, 5 }, (RectPos){ 0, 1 }, &top, &bottom,
                   &left, &right);
    CHECK(top == 0 && bottom == 2, "lines ordered");
    CHECK(left == 1 && right == 5, "columns ordered");

    rect_normalize((RectPos){ 0, 1 }, (RectPos){ 2, 5 }, &top, &bottom,
                   &left, &right);
    CHECK(top == 0 && bottom == 2 && left == 1 && right == 5,
          "already ordered stays");

    rect_normalize((RectPos){ 1, 7 }, (RectPos){ 1, 3 }, &top, &bottom,
                   &left, &right);
    CHECK(top == 1 && bottom == 1 && left == 3 && right == 7,
          "single line block orders columns");
}

static void test_line_length(void)
{
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(buffer, "hello\n\ttabbed\n\nlast", -1);
    CHECK(rect_line_length(buffer, 0) == 5, "plain line length");
    CHECK(rect_line_length(buffer, 1) == 7, "tab counts as one char");
    CHECK(rect_line_length(buffer, 2) == 0, "empty line length");
    CHECK(rect_line_length(buffer, 3) == 4, "last line length");
    g_object_unref(buffer);
}

static void test_extract(void)
{
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(buffer, "hello world\nfoo\nbar baz\n", -1);

    g_autofree gchar *text = rect_extract(buffer, 0, 2, 0, 5);
    CHECK(g_strcmp0(text, "hello\nfoo\nbar b") == 0, "full block extract");

    g_free(text);
    text = rect_extract(buffer, 0, 2, 6, 11);
    CHECK(g_strcmp0(text, "world\n\nz") == 0,
          "short lines clamp and yield empty segments");

    g_free(text);
    text = rect_extract(buffer, 1, 1, 1, 3);
    CHECK(g_strcmp0(text, "oo") == 0, "single line block");

    g_free(text);
    text = rect_extract(buffer, 5, 9, 0, 2);
    CHECK(g_strcmp0(text, "") == 0, "out of range block is empty");
    g_object_unref(buffer);
}

static void test_replace(void)
{
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(buffer, "hello world\nfoo\nbar baz\n", -1);

    CHECK(rect_replace(buffer, 0, 2, 0, 5, "AAAA\nBB\nCC"), "replace ok");
    g_autofree gchar *all = NULL;
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    all = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    CHECK(g_strcmp0(all, "AAAA world\nBB\nCCaz\n") == 0,
          "replace swaps each line segment");

    g_object_unref(buffer);
    buffer = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(buffer, "hello world\nfoo\nbar baz\n", -1);
    CHECK(rect_replace(buffer, 0, 2, 0, 5, "Q"), "single piece replace ok");
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_free(all);
    all = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    CHECK(g_strcmp0(all, "Q world\n\naz\n") == 0,
          "missing pieces delete the remaining segments");

    g_object_unref(buffer);
    buffer = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(buffer, "ab\ncd\n", -1);
    CHECK(rect_replace(buffer, 0, 1, 0, 2, "X\nY\nZ\nW"), "extra pieces ok");
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_free(all);
    all = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    CHECK(g_strcmp0(all, "X\nY\nZ\nW\n") == 0,
          "extra text lines are appended after the block");

    CHECK(!rect_replace(buffer, 9, 12, 0, 1, "nope"),
          "out of range replace fails");
    g_object_unref(buffer);
}

static void test_multibyte(void)
{
    GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
    gtk_text_buffer_set_text(buffer, "héllo wörld\nfoo\n", -1);
    g_autofree gchar *text = rect_extract(buffer, 0, 0, 1, 5);
    CHECK(g_strcmp0(text, "éllo") == 0, "columns count characters");
    CHECK(rect_replace(buffer, 0, 0, 1, 5, "XY"), "multibyte replace ok");
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree gchar *all = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    CHECK(g_strcmp0(all, "hXY wörld\nfoo\n") == 0,
          "multibyte segment replaced by characters");
    g_object_unref(buffer);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    test_normalize();
    test_line_length();
    test_extract();
    test_replace();
    test_multibyte();
    if (failures == 0) g_print("rectsel: all tests passed\n");
    return failures == 0 ? 0 : 1;
}

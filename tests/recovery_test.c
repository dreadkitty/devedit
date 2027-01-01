/* Unit tests for crash recovery snapshots. The recovery directory is
 * redirected into a temporary directory via XDG_CACHE_HOME, so tests
 * never touch the real user cache. */

#include <gtk/gtk.h>

#include <string.h>

#include <glib/gstdio.h>

#include "recovery.h"

static gint failures = 0;

#define CHECK(cond, msg) G_STMT_START { \
    if (!(cond)) { g_printerr("  [FAIL] %s\n", msg); failures++; } \
} G_STMT_END

static void test_roundtrip(void)
{
    GError *error = NULL;
    CHECK(recovery_write("/tmp/foo.txt", "hello\nwörld\n", &error),
          "write snapshot");
    g_autofree gchar *path = recovery_file_path("/tmp/foo.txt");
    gchar *doc_path = NULL, *text = NULL;
    CHECK(recovery_read(path, &doc_path, &text, &error), "read snapshot");
    CHECK(g_strcmp0(doc_path, "/tmp/foo.txt") == 0, "original path preserved");
    CHECK(g_strcmp0(text, "hello\nwörld\n") == 0, "text preserved exactly");
    g_free(doc_path);
    g_free(text);
    CHECK(recovery_remove("/tmp/foo.txt", &error), "remove snapshot");
    CHECK(!g_file_test(path, G_FILE_TEST_EXISTS), "snapshot file gone");
    CHECK(recovery_remove("/tmp/foo.txt", &error),
          "removing missing snapshot is not an error");
    g_clear_error(&error);
}

static void test_paths(void)
{
    g_autofree gchar *a = recovery_file_path("/tmp/a.txt");
    g_autofree gchar *b = recovery_file_path("/tmp/a.txt");
    g_autofree gchar *c = recovery_file_path("/tmp/b.txt");
    CHECK(g_strcmp0(a, b) == 0, "same path gives same snapshot file");
    CHECK(g_strcmp0(a, c) != 0, "different paths give different files");
}

static void test_scan(void)
{
    GError *error = NULL;
    CHECK(recovery_write("/tmp/one.txt", "first\n", &error), "write one");
    CHECK(recovery_write("/tmp/two.txt", "second\n", &error), "write two");

    GList *entries = recovery_scan(&error);
    CHECK(g_list_length(entries) == 2, "scan finds both snapshots");
    gboolean found_one = FALSE, found_two = FALSE;
    for (GList *l = entries; l != NULL; l = l->next) {
        RecoveryEntry *e = l->data;
        if (g_strcmp0(e->doc_path, "/tmp/one.txt") == 0) found_one = TRUE;
        if (g_strcmp0(e->doc_path, "/tmp/two.txt") == 0) found_two = TRUE;
        CHECK(g_str_has_suffix(e->file_path, ".rec"), "entry has rec file");
    }
    CHECK(found_one && found_two, "entries carry original paths");
    recovery_entries_free(entries);

    CHECK(recovery_remove("/tmp/one.txt", &error), "remove one");
    entries = recovery_scan(&error);
    CHECK(g_list_length(entries) == 1, "scan after removal");
    recovery_entries_free(entries);
    CHECK(recovery_remove("/tmp/two.txt", &error), "cleanup two");
    g_clear_error(&error);
}

static void test_untitled(void)
{
    GError *error = NULL;
    gchar *file = NULL;
    CHECK(recovery_write_untitled("quick note\n", NULL, &file, &error),
          "write untitled snapshot");
    CHECK(file != NULL, "untitled snapshot has file path");

    gchar *updated_file = NULL;
    CHECK(recovery_write_untitled("updated note\n", file, &updated_file, &error),
          "update untitled snapshot");
    CHECK(g_strcmp0(file, updated_file) == 0,
          "repeated snapshots reuse the same file");
    g_free(file);
    file = updated_file;

    gchar *doc_path = (gchar *)0x1, *text = NULL;
    CHECK(recovery_read(file, &doc_path, &text, &error),
          "read untitled snapshot");
    CHECK(doc_path == NULL, "untitled snapshot has no doc path");
    CHECK(g_strcmp0(text, "updated note\n") == 0, "updated text preserved");
    g_free(doc_path);
    g_free(text);

    GList *entries = recovery_scan(&error);
    CHECK(g_list_length(entries) == 1,
          "repeated snapshots do not create duplicate recovery entries");
    gboolean found = FALSE;
    for (GList *l = entries; l != NULL; l = l->next) {
        RecoveryEntry *e = l->data;
        if (e->doc_path == NULL && g_strcmp0(e->file_path, file) == 0)
            found = TRUE;
    }
    CHECK(found, "scan lists untitled snapshot");
    recovery_entries_free(entries);

    CHECK(recovery_remove_file(file, &error), "remove untitled by file");
    CHECK(!g_file_test(file, G_FILE_TEST_EXISTS), "untitled file gone");
    g_free(file);
    g_clear_error(&error);
}

static void test_malformed_skipped(void)
{
    g_autofree gchar *dir = recovery_dir();
    g_autofree gchar *bad = g_build_filename(dir, "deadbeef.rec", NULL);
    CHECK(g_file_set_contents(bad, "not a recovery file\n", -1, NULL),
          "write malformed file");
    GList *entries = recovery_scan(NULL);
    CHECK(entries == NULL, "malformed snapshot skipped by scan");
    recovery_entries_free(entries);
    g_unlink(bad);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    GError *error = NULL;
    g_autofree gchar *tmp = g_dir_make_tmp("devedit-recovery-test-XXXXXX",
                                           &error);
    if (tmp == NULL) {
        g_printerr("cannot create temp dir: %s\n", error->message);
        return 1;
    }
    g_setenv("XDG_CACHE_HOME", tmp, TRUE);

    test_roundtrip();
    test_paths();
    test_scan();
    test_untitled();
    test_malformed_skipped();

    if (failures == 0) g_print("recovery: all tests passed\n");
    return failures == 0 ? 0 : 1;
}

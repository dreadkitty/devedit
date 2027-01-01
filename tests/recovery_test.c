#define _POSIX_C_SOURCE 200809L

/* Unit tests for crash recovery snapshots. The recovery directory is
 * redirected into a temporary directory via XDG_CACHE_HOME, so tests
 * never touch the real user cache. */

#include <gtk/gtk.h>

#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <utime.h>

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

    /* Recovery scans must ignore symlinks, even when they target a valid
     * snapshot inside the recovery directory. */
    g_autofree gchar *one_path = recovery_file_path("/tmp/one.txt");
    g_autofree gchar *two_path = recovery_file_path("/tmp/two.txt");
    g_autofree gchar *rec_dir = recovery_dir();
    g_autofree gchar *link_path = g_build_filename(rec_dir, "linked.rec", NULL);
    CHECK(symlink(one_path, link_path) == 0, "create recovery symlink");
    struct utimbuf older = { .actime = 100, .modtime = 100 };
    struct utimbuf newer = { .actime = 200, .modtime = 200 };
    CHECK(utime(one_path, &older) == 0, "set older snapshot time");
    CHECK(utime(two_path, &newer) == 0, "set newer snapshot time");

    GList *entries = recovery_scan(&error);
    CHECK(g_list_length(entries) == 2, "scan finds snapshots but skips symlinks");
    CHECK(entries != NULL &&
          g_strcmp0(((RecoveryEntry *)entries->data)->doc_path, "/tmp/two.txt") == 0,
          "scan lists newest recovery snapshot first");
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
    g_unlink(link_path);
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


static void test_read_rejects_unsafe_files(void)
{
    GError *error = NULL;
    CHECK(recovery_write("/tmp/safe-read.txt", "snapshot\\n", &error),
          "write source snapshot");
    g_autofree gchar *source = recovery_file_path("/tmp/safe-read.txt");
    g_autofree gchar *rec_dir = recovery_dir();
    g_autofree gchar *link = g_build_filename(rec_dir, "linked-read.rec", NULL);
    CHECK(symlink(source, link) == 0, "create read symlink");
    gchar *doc_path = NULL, *text = NULL;
    CHECK(!recovery_read(link, &doc_path, &text, &error),
          "reader refuses symlink snapshots");
    g_clear_error(&error);
    g_free(doc_path);
    g_free(text);

    g_autofree gchar *large = g_build_filename(rec_dir, "large.rec", NULL);
    int fd = g_open(large, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    CHECK(fd >= 0, "create oversized snapshot");
    if (fd >= 0) {
        CHECK(ftruncate(fd, (off_t)(50u * 1024u * 1024u + 4097u)) == 0,
              "extend oversized snapshot");
        close(fd);
        doc_path = NULL;
        text = NULL;
        CHECK(!recovery_read(large, &doc_path, &text, &error),
              "reader rejects oversized snapshots before allocation");
        g_clear_error(&error);
        g_free(doc_path);
        g_free(text);
    }
    g_unlink(link);
    g_unlink(large);
    CHECK(recovery_remove("/tmp/safe-read.txt", &error), "remove source snapshot");
    g_clear_error(&error);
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
    test_read_rejects_unsafe_files();

    if (failures == 0) g_print("recovery: all tests passed\n");
    return failures == 0 ? 0 : 1;
}

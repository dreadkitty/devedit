#define _POSIX_C_SOURCE 200809L

#include <gio/gio.h>
#include <glib/gstdio.h>

#include <string.h>
#include <unistd.h>

#include "file_index.h"

static gint failures = 0;

#define CHECK(cond, msg) G_STMT_START { \
    if (!(cond)) { g_printerr("  [FAIL] %s\n", msg); failures++; } \
} G_STMT_END

static gboolean write_file(const gchar *path)
{
    return g_file_set_contents(path, "test\n", -1, NULL);
}

static gboolean has_suffix(GPtrArray *files, const gchar *suffix)
{
    for (guint i = 0; i < files->len; i++) {
        if (g_str_has_suffix(g_ptr_array_index(files, i), suffix)) return TRUE;
    }
    return FALSE;
}

static void test_collection(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree gchar *root = g_dir_make_tmp("devedit-index-XXXXXX", &error);
    CHECK(root != NULL, "create temporary workspace");
    if (root == NULL) return;

    g_autofree gchar *sub = g_build_filename(root, "sub", NULL);
    g_autofree gchar *hidden = g_build_filename(root, ".hidden", NULL);
    g_autofree gchar *a = g_build_filename(root, "a.txt", NULL);
    g_autofree gchar *secret = g_build_filename(root, ".secret", NULL);
    g_autofree gchar *b = g_build_filename(sub, "b.txt", NULL);
    g_autofree gchar *hidden_file = g_build_filename(hidden, "inside.txt", NULL);
    g_autofree gchar *file_link = g_build_filename(root, "linked.txt", NULL);
    g_autofree gchar *dir_link = g_build_filename(root, "linked-dir", NULL);

    CHECK(g_mkdir(sub, 0700) == 0, "create visible subdirectory");
    CHECK(g_mkdir(hidden, 0700) == 0, "create hidden subdirectory");
    CHECK(write_file(a), "create root file");
    CHECK(write_file(secret), "create hidden file");
    CHECK(write_file(b), "create nested file");
    CHECK(write_file(hidden_file), "create file in hidden directory");
    CHECK(symlink(a, file_link) == 0, "create file symlink");
    CHECK(symlink(sub, dir_link) == 0, "create directory symlink");

    gboolean truncated = FALSE;
    g_autoptr(GPtrArray) files = dev_file_index_collect(
        root, 0, FALSE, NULL, &truncated, &error);
    CHECK(files != NULL, "collect workspace files");
    CHECK(error == NULL, "successful scan has no error");
    if (files != NULL) {
        CHECK(files->len == 2, "default scan skips hidden entries and symlinks");
        CHECK(has_suffix(files, "/a.txt"), "root file is indexed");
        CHECK(has_suffix(files, "/sub/b.txt"), "nested file is indexed");
        CHECK(!truncated, "small workspace is not truncated");
        CHECK(strcmp(g_ptr_array_index(files, 0), g_ptr_array_index(files, 1)) < 0,
              "results are sorted by bytewise path");
    }

    g_clear_pointer(&files, g_ptr_array_unref);
    files = dev_file_index_collect(root, 0, TRUE, NULL, &truncated, &error);
    CHECK(files != NULL, "collect hidden files when requested");
    if (files != NULL) {
        CHECK(files->len == 4, "hidden files are included but symlinks remain excluded");
        CHECK(has_suffix(files, "/.secret"), "hidden root file is included");
        CHECK(has_suffix(files, "/.hidden/inside.txt"), "hidden directory is traversed");
    }

    g_clear_pointer(&files, g_ptr_array_unref);
    files = dev_file_index_collect(root, 1, TRUE, NULL, &truncated, &error);
    CHECK(files != NULL, "collect with a file limit");
    CHECK(files == NULL || files->len == 1, "file limit is respected");
    CHECK(truncated, "file limit reports truncation");

    g_clear_pointer(&files, g_ptr_array_unref);
    g_autoptr(GCancellable) cancellable = g_cancellable_new();
    g_cancellable_cancel(cancellable);
    files = dev_file_index_collect(root, 0, FALSE, cancellable, NULL, &error);
    CHECK(files == NULL, "cancelled scan returns NULL");
    CHECK(error != NULL && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED),
          "cancelled scan reports G_IO_ERROR_CANCELLED");
    g_clear_error(&error);

    g_unlink(file_link);
    g_unlink(dir_link);
    g_unlink(a);
    g_unlink(secret);
    g_unlink(b);
    g_unlink(hidden_file);
    g_rmdir(sub);
    g_rmdir(hidden);
    g_rmdir(root);
}

static void test_exact_file_limit(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree gchar *root = g_dir_make_tmp("devedit-index-exact-XXXXXX", &error);
    CHECK(root != NULL, "create exact-limit workspace");
    if (root == NULL) return;

    g_autofree gchar *empty = g_build_filename(root, "z-empty", NULL);
    g_autofree gchar *only = g_build_filename(root, "a-only.txt", NULL);
    CHECK(g_mkdir(empty, 0700) == 0, "create empty directory after the indexed file alphabetically");
    CHECK(write_file(only), "create only indexed file");

    gboolean truncated = TRUE;
    g_autoptr(GPtrArray) files = dev_file_index_collect(
        root, 1, TRUE, NULL, &truncated, &error);
    CHECK(files != NULL, "collect workspace at exact file limit");
    CHECK(files != NULL && files->len == 1, "exact-limit scan keeps its one file");
    CHECK(!truncated, "empty directories do not falsely report file truncation");
    CHECK(error == NULL, "exact-limit scan has no error");

    g_autofree gchar *nested = g_build_filename(root, "nested", NULL);
    g_autofree gchar *extra = g_build_filename(nested, "extra.txt", NULL);
    CHECK(g_mkdir(nested, 0700) == 0, "create nested directory with an extra file");
    CHECK(write_file(extra), "create file beyond the limit");

    g_clear_pointer(&files, g_ptr_array_unref);
    files = dev_file_index_collect(root, 1, TRUE, NULL, &truncated, &error);
    CHECK(files != NULL && files->len == 1, "over-limit scan still respects file limit");
    CHECK(truncated, "an omitted regular file reports truncation");

    g_unlink(extra);
    g_rmdir(nested);
    g_unlink(only);
    g_rmdir(empty);
    g_rmdir(root);
}

static void test_invalid_roots(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree gchar *root = g_dir_make_tmp("devedit-index-invalid-XXXXXX", &error);
    CHECK(root != NULL, "create invalid-root fixture");
    if (root == NULL) return;

    g_autofree gchar *file = g_build_filename(root, "not-a-directory", NULL);
    g_autofree gchar *root_link = g_build_filename(root, "directory-link", NULL);
    gboolean truncated = TRUE;

    GPtrArray *files = dev_file_index_collect(NULL, 0, FALSE, NULL,
                                               &truncated, &error);
    CHECK(files == NULL, "NULL root is rejected");
    CHECK(error != NULL && g_error_matches(error, G_IO_ERROR,
                                           G_IO_ERROR_INVALID_ARGUMENT),
          "NULL root reports INVALID_ARGUMENT");
    CHECK(!truncated, "invalid root clears the truncated flag");
    g_clear_error(&error);

    files = dev_file_index_collect("", 0, FALSE, NULL, NULL, &error);
    CHECK(files == NULL, "empty root is rejected");
    CHECK(error != NULL && g_error_matches(error, G_IO_ERROR,
                                           G_IO_ERROR_INVALID_ARGUMENT),
          "empty root reports INVALID_ARGUMENT");
    g_clear_error(&error);

    CHECK(write_file(file), "create non-directory root fixture");
    CHECK(symlink(root, root_link) == 0, "create workspace-root symlink");

    files = dev_file_index_collect(root_link, 0, FALSE, NULL, NULL, &error);
    CHECK(files == NULL, "symlink workspace root is rejected");
    CHECK(error != NULL && g_error_matches(error, G_IO_ERROR,
                                           G_IO_ERROR_NOT_DIRECTORY),
          "symlink workspace root reports NOT_DIRECTORY");
    g_clear_error(&error);

    files = dev_file_index_collect(file, 0, FALSE, NULL, NULL, &error);
    CHECK(files == NULL, "non-directory root is rejected");
    CHECK(error != NULL && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_DIRECTORY),
          "non-directory root reports NOT_DIRECTORY");
    g_clear_error(&error);

    files = dev_file_index_collect("/path/that/does/not/exist/devedit", 0,
                                   FALSE, NULL, NULL, &error);
    CHECK(files == NULL, "missing root is rejected");
    CHECK(error != NULL, "missing root reports an error");
    g_clear_error(&error);

    g_unlink(root_link);
    g_unlink(file);
    g_rmdir(root);
}

int main(void)
{
    test_collection();
    test_exact_file_limit();
    test_invalid_roots();
    if (failures == 0) g_print("file-index: all tests passed\n");
    return failures == 0 ? 0 : 1;
}

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif

#include "file_index.h"

#include <errno.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>

#define INDEX_DEFAULT_FILES 10000u
#define INDEX_MAX_ENTRIES 250000u
#define INDEX_MAX_DEPTH 64u

typedef struct {
    GPtrArray *files;
    guint max_files;
    guint entries;
    gboolean include_hidden;
    gboolean truncated;
    GCancellable *cancel;
} IndexState;

/* g_ptr_array_sort passes addresses of the array elements to its comparator. */
static gint compare_paths(gconstpointer a, gconstpointer b)
{
    const gchar *const *left = a;
    const gchar *const *right = b;
    return strcmp(*left, *right);
}

static gboolean cancelled(IndexState *state, GError **error)
{
    return state->cancel != NULL &&
        g_cancellable_set_error_if_cancelled(state->cancel, error);
}

static gboolean index_directory(IndexState *state, const gchar *path,
                                guint depth, GError **error)
{
    if (cancelled(state, error)) return FALSE;
    /* An unreadable nested directory should not prevent navigation elsewhere. */
    GDir *dir = g_dir_open(path, 0, depth == 0 ? error : NULL);
    if (dir == NULL) return depth != 0;

    g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
    const gchar *name;
    while ((name = g_dir_read_name(dir)) != NULL) {
        if (cancelled(state, error)) {
            g_dir_close(dir);
            return FALSE;
        }
        if (state->entries >= INDEX_MAX_ENTRIES) {
            state->truncated = TRUE;
            break;
        }
        state->entries++;
        if (!state->include_hidden && name[0] == '.') continue;
        g_ptr_array_add(names, g_strdup(name));
    }
    g_dir_close(dir);
    g_ptr_array_sort(names, compare_paths);

    for (guint i = 0; i < names->len; i++) {
        if (cancelled(state, error)) return FALSE;
        g_autofree gchar *full = g_build_filename(path, g_ptr_array_index(names, i), NULL);
        GStatBuf st;
        if (g_lstat(full, &st) != 0) continue;
        if (S_ISREG(st.st_mode)) {
            /* Only report truncation when another regular file is actually
             * omitted; empty directories after the final indexed file do not
             * make the result set incomplete. */
            if (state->files->len >= state->max_files) {
                state->truncated = TRUE;
                break;
            }
            g_ptr_array_add(state->files, g_steal_pointer(&full));
        } else if (S_ISDIR(st.st_mode)) {
            if (depth >= INDEX_MAX_DEPTH || state->entries >= INDEX_MAX_ENTRIES) {
                state->truncated = TRUE;
                continue;
            }
            if (!index_directory(state, full, depth + 1, error)) return FALSE;
            if (state->truncated) break;
        }
        /* Symbolic links and other file types are omitted. */
    }
    return TRUE;
}

GPtrArray *dev_file_index_collect(const gchar *root, guint max_files,
                                 gboolean include_hidden,
                                 GCancellable *cancellable,
                                 gboolean *truncated, GError **error)
{
    g_return_val_if_fail(error == NULL || *error == NULL, NULL);
    if (truncated != NULL) *truncated = FALSE;
    if (root == NULL || *root == '\0') {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                            "A workspace folder is required");
        return NULL;
    }
    g_autofree gchar *absolute = g_canonicalize_filename(root, NULL);
    GStatBuf st;
    if (g_lstat(absolute, &st) != 0) {
        gint saved_errno = errno;
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(saved_errno),
                    "Cannot open workspace folder: %s", g_strerror(saved_errno));
        return NULL;
    }
    if (!S_ISDIR(st.st_mode)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_DIRECTORY,
                            "The workspace root is not a directory");
        return NULL;
    }
    IndexState state = {
        .files = g_ptr_array_new_with_free_func(g_free),
        .max_files = max_files != 0 ? max_files : INDEX_DEFAULT_FILES,
        .include_hidden = include_hidden,
        .cancel = cancellable
    };
    if (!index_directory(&state, absolute, 0, error)) {
        g_ptr_array_unref(state.files);
        return NULL;
    }
    g_ptr_array_sort(state.files, compare_paths);
    if (truncated != NULL) *truncated = state.truncated;
    return state.files;
}

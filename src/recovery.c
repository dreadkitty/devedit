/* DevEdit crash recovery snapshots. Each modified document gets a
 * snapshot file named by the hash of its path; the file starts with a
 * magic line carrying the original path, followed by the document
 * text. Writes are atomic (temporary file + rename). */

#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "recovery.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <glib/gstdio.h>

#define RECOVERY_MAX_FILE_BYTES (50u * 1024u * 1024u + 4096u)

gchar *recovery_dir(void)
{
    return g_build_filename(g_get_user_cache_dir(), "devedit", "recovery",
                            NULL);
}

gchar *recovery_file_path(const gchar *doc_path)
{
    g_autofree gchar *hash =
        g_compute_checksum_for_string(G_CHECKSUM_SHA256, doc_path, -1);
    g_autofree gchar *dir = recovery_dir();
    g_autofree gchar *name = g_strdup_printf("%.16s.rec", hash);
    return g_build_filename(dir, name, NULL);
}

/* Persist the snapshot contents before publishing the new name. The
 * directory fsync makes the rename durable across a sudden power loss. */
static gboolean write_snapshot_atomic(const gchar *final, const gchar *content,
                                      GError **error)
{
    g_autofree gchar *dir = g_path_get_dirname(final);
    g_autofree gchar *tmpl =
        g_build_filename(dir, ".devedit-recovery-XXXXXX", NULL);
    int fd = g_mkstemp_full(tmpl, O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
                    "Cannot create recovery snapshot: %s", tmpl);
        return FALSE;
    }

    gsize length = strlen(content);
    if (length > RECOVERY_MAX_FILE_BYTES) {
        close(fd);
        g_unlink(tmpl);
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
                    "Recovery snapshot exceeds the %u-byte limit", RECOVERY_MAX_FILE_BYTES);
        return FALSE;
    }
    gsize written = 0;
    const gchar *operation = "write";
    while (written < length) {
        ssize_t n = write(fd, content + written, length - written);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (n == 0) errno = EIO;
            goto fail;
        }
        written += (gsize)n;
    }

    operation = "sync";
    while (fsync(fd) != 0) {
        if (errno == EINTR) continue;
        goto fail;
    }

    operation = "close";
    if (close(fd) != 0) {
        fd = -1;
        goto fail;
    }
    fd = -1;

    operation = "install";
    if (g_rename(tmpl, final) != 0) goto fail;

    int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) {
        if (fsync(dfd) != 0)
            g_warning("recovery directory fsync failed for %s: %s",
                      dir, g_strerror(errno));
        if (close(dfd) != 0)
            g_warning("recovery directory close failed for %s: %s",
                      dir, g_strerror(errno));
    } else {
        g_warning("cannot open recovery directory for fsync %s: %s",
                  dir, g_strerror(errno));
    }
    return TRUE;

fail:
    {
        gint saved_errno = errno;
        if (fd >= 0) close(fd);
        g_unlink(tmpl);
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(saved_errno),
                    "Cannot %s recovery snapshot %s: %s",
                    operation, final, g_strerror(saved_errno));
    }
    return FALSE;
}

gboolean recovery_write(const gchar *doc_path, const gchar *text,
                        GError **error)
{
    g_return_val_if_fail(doc_path != NULL && *doc_path != '\0', FALSE);
    g_autofree gchar *dir = recovery_dir();
    if (g_mkdir_with_parents(dir, 0700) != 0) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
                    "Cannot create recovery directory: %s", dir);
        return FALSE;
    }
    g_autofree gchar *final = recovery_file_path(doc_path);
    g_autofree gchar *content =
        g_strdup_printf("%s %s\n%s", DEVEDIT_RECOVERY_MAGIC, doc_path,
                        text != NULL ? text : "");
    return write_snapshot_atomic(final, content, error);
}

gboolean recovery_remove(const gchar *doc_path, GError **error)
{
    g_autofree gchar *final = recovery_file_path(doc_path);
    if (g_unlink(final) != 0 && errno != ENOENT) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
                    "Cannot remove recovery snapshot: %s", final);
        return FALSE;
    }
    return TRUE;
}

static void recovery_entry_free(gpointer data)
{
    RecoveryEntry *e = data;
    g_free(e->doc_path);
    g_free(e->file_path);
    g_free(e);
}

static gint compare_recovery_entries(gconstpointer a, gconstpointer b)
{
    const RecoveryEntry *left = a;
    const RecoveryEntry *right = b;
    GStatBuf left_st = {0}, right_st = {0};
    gboolean have_left = g_lstat(left->file_path, &left_st) == 0;
    gboolean have_right = g_lstat(right->file_path, &right_st) == 0;

    if (have_left && have_right) {
        if (left_st.st_mtime > right_st.st_mtime) return -1;
        if (left_st.st_mtime < right_st.st_mtime) return 1;
    }
    return g_strcmp0(left->file_path, right->file_path);
}

void recovery_entries_free(GList *entries)
{
    g_list_free_full(entries, recovery_entry_free);
}

gboolean recovery_read(const gchar *file_path, gchar **doc_path_out,
                       gchar **text_out, GError **error)
{
    g_return_val_if_fail(file_path != NULL, FALSE);
    g_return_val_if_fail(doc_path_out != NULL, FALSE);
    g_return_val_if_fail(text_out != NULL, FALSE);
    *doc_path_out = NULL;
    *text_out = NULL;

    int fd = g_open(file_path,
                    O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0);
    if (fd < 0) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
                    "Cannot open recovery snapshot: %s", file_path);
        return FALSE;
    }
    struct stat st = {0};
    if (fstat(fd, &st) != 0) {
        gint saved_errno = errno;
        close(fd);
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(saved_errno),
                    "Cannot stat recovery snapshot: %s", file_path);
        return FALSE;
    }
    if (!S_ISREG(st.st_mode) || st.st_size < 0 ||
        (guint64)st.st_size > RECOVERY_MAX_FILE_BYTES) {
        close(fd);
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
                    "Invalid or oversized recovery snapshot: %s", file_path);
        return FALSE;
    }

    g_autoptr(GByteArray) bytes = g_byte_array_new();
    guint8 chunk[8192];
    for (;;) {
        ssize_t n = read(fd, chunk, sizeof chunk);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            gint saved_errno = errno;
            close(fd);
            g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(saved_errno),
                        "Cannot read recovery snapshot: %s", file_path);
            return FALSE;
        }
        if (n == 0) break;
        if ((gsize)n > RECOVERY_MAX_FILE_BYTES - bytes->len) {
            close(fd);
            g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
                        "Oversized recovery snapshot: %s", file_path);
            return FALSE;
        }
        g_byte_array_append(bytes, chunk, (guint)n);
    }
    if (close(fd) != 0) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
                    "Cannot close recovery snapshot: %s", file_path);
        return FALSE;
    }
    if (memchr(bytes->data, '\0', bytes->len) != NULL) {
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
                    "Malformed recovery snapshot: %s", file_path);
        return FALSE;
    }
    g_byte_array_append(bytes, (const guint8 *)"", 1);
    const gchar *content = (const gchar *)bytes->data;
    const gchar *nl = strchr(content, '\n');
    if (nl == NULL) {
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
                    "Malformed recovery snapshot: %s", file_path);
        return FALSE;
    }
    g_autofree gchar *header = g_strndup(content, (gsize)(nl - content));
    g_auto(GStrv) parts = g_strsplit(header, " ", 2);
    if (g_strv_length(parts) != 2 ||
        g_strcmp0(parts[0], DEVEDIT_RECOVERY_MAGIC) != 0 ||
        parts[1][0] == '\0') {
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
                    "Malformed recovery snapshot: %s", file_path);
        return FALSE;
    }
    if (g_strcmp0(parts[1], "UNTITLED") != 0)
        *doc_path_out = g_strdup(parts[1]);
    *text_out = g_strdup(nl + 1);
    return TRUE;
}

gboolean recovery_write_untitled(const gchar *text,
                                 const gchar *existing_file_path,
                                 gchar **file_path_out, GError **error)
{
    g_return_val_if_fail(file_path_out != NULL, FALSE);
    *file_path_out = NULL;

    g_autofree gchar *dir = recovery_dir();
    if (g_mkdir_with_parents(dir, 0700) != 0) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
                    "Cannot create recovery directory: %s", dir);
        return FALSE;
    }

    g_autofree gchar *generated_name = NULL;
    if (existing_file_path == NULL) {
        g_autofree gchar *uuid = g_uuid_string_random();
        generated_name = g_strdup_printf("untitled-%s.rec", uuid);
        existing_file_path = generated_name;
    }
    g_autofree gchar *final = g_path_is_absolute(existing_file_path)
        ? g_strdup(existing_file_path)
        : g_build_filename(dir, existing_file_path, NULL);
    g_autofree gchar *content =
        g_strdup_printf("%s UNTITLED\n%s", DEVEDIT_RECOVERY_MAGIC,
                        text != NULL ? text : "");
    if (!write_snapshot_atomic(final, content, error)) return FALSE;
    *file_path_out = g_strdup(final);
    return TRUE;
}

gboolean recovery_remove_file(const gchar *file_path, GError **error)
{
    if (g_unlink(file_path) != 0 && errno != ENOENT) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
                    "Cannot remove recovery snapshot: %s", file_path);
        return FALSE;
    }
    return TRUE;
}

GList *recovery_scan(GError **error)
{
    g_autofree gchar *dir = recovery_dir();
    GError *local = NULL;
    GDir *d = g_dir_open(dir, 0, &local);
    if (d == NULL) {
        if (g_error_matches(local, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
            g_error_free(local);
            return NULL; /* no recovery directory yet */
        }
        g_propagate_error(error, local);
        return NULL;
    }
    GList *entries = NULL;
    const gchar *name;
    while ((name = g_dir_read_name(d)) != NULL) {
        if (!g_str_has_suffix(name, ".rec")) continue;
        g_autofree gchar *path = g_build_filename(dir, name, NULL);
        GStatBuf st;
        if (g_lstat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        gchar *doc_path = NULL, *text = NULL;
        if (!recovery_read(path, &doc_path, &text, NULL)) {
            g_free(doc_path);
            g_free(text);
            continue; /* skip unreadable entries */
        }
        g_free(text);
        RecoveryEntry *e = g_new0(RecoveryEntry, 1);
        e->doc_path = doc_path;
        e->file_path = g_steal_pointer(&path);
        entries = g_list_prepend(entries, e);
    }
    g_dir_close(d);
    entries = g_list_sort(entries, compare_recovery_entries);
    return entries;
}

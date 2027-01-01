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

#include <gio/gunixoutputstream.h>
#include <glib/gstdio.h>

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

gboolean recovery_write(const gchar *doc_path, const gchar *text,
                        GError **error)
{
    g_autofree gchar *dir = recovery_dir();
    if (g_mkdir_with_parents(dir, 0700) != 0) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
                    "Cannot create recovery directory: %s", dir);
        return FALSE;
    }
    g_autofree gchar *final = recovery_file_path(doc_path);
    g_autofree gchar *tmpl = g_strdup_printf("%s.XXXXXX", final);
    gint fd = g_mkstemp_full(tmpl, O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
                    "Cannot create recovery snapshot: %s", tmpl);
        return FALSE;
    }
    g_autofree gchar *content =
        g_strdup_printf("%s %s\n%s", DEVEDIT_RECOVERY_MAGIC, doc_path,
                        text != NULL ? text : "");
    GOutputStream *os = g_unix_output_stream_new(fd, TRUE);
    gsize written = 0;
    gboolean ok = g_output_stream_write_all(os, content, strlen(content),
                                            &written, NULL, error);
    g_object_unref(os);
    if (ok && g_rename(tmpl, final) != 0) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
                    "Cannot install recovery snapshot: %s", final);
        g_unlink(tmpl);
        ok = FALSE;
    }
    return ok;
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

void recovery_entries_free(GList *entries)
{
    g_list_free_full(entries, recovery_entry_free);
}

gboolean recovery_read(const gchar *file_path, gchar **doc_path_out,
                       gchar **text_out, GError **error)
{
    g_autofree gchar *content = NULL;
    if (!g_file_get_contents(file_path, &content, NULL, error))
        return FALSE;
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
    *doc_path_out = g_strdup(parts[1]);
    if (g_strcmp0(parts[1], "UNTITLED") == 0) {
        g_free(*doc_path_out);
        *doc_path_out = NULL;
    }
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
    g_autofree gchar *tmpl = g_strdup_printf("%s.XXXXXX", final);
    gint fd = g_mkstemp_full(tmpl, O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
                    "Cannot create recovery snapshot: %s", tmpl);
        return FALSE;
    }

    g_autofree gchar *content =
        g_strdup_printf("%s UNTITLED\n%s", DEVEDIT_RECOVERY_MAGIC,
                        text != NULL ? text : "");
    GOutputStream *os = g_unix_output_stream_new(fd, TRUE);
    gsize written = 0;
    gboolean ok = g_output_stream_write_all(os, content, strlen(content),
                                            &written, NULL, error);
    g_object_unref(os);
    if (!ok) {
        g_unlink(tmpl);
        return FALSE;
    }
    if (g_rename(tmpl, final) != 0) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
                    "Cannot install recovery snapshot: %s", final);
        g_unlink(tmpl);
        return FALSE;
    }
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
    return g_list_reverse(entries);
}

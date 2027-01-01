#ifndef DEVEDIT_RECOVERY_H
#define DEVEDIT_RECOVERY_H

#include <gtk/gtk.h>

G_BEGIN_DECLS

/* Crash recovery for unsaved changes.
 * Modified documents are snapshotted to the user cache directory so a
 * crash or kill does not lose work. Pure file logic, unit-testable
 * without a display. */

#define DEVEDIT_RECOVERY_MAGIC "DEVEDIT-RECOVERY-1"

typedef struct {
    gchar *doc_path;   /* original document path */
    gchar *file_path;  /* recovery snapshot file */
} RecoveryEntry;

/* Directory holding recovery snapshots (created on demand). */
gchar *recovery_dir(void);

/* Snapshot file path for a document path. */
gchar *recovery_file_path(const gchar *doc_path);

/* Atomically writes a snapshot: magic line with the original path,
 * then the document text. Returns TRUE on success. */
gboolean recovery_write(const gchar *doc_path, const gchar *text,
                        GError **error);

/* Removes a document's snapshot. Missing files are not an error. */
gboolean recovery_remove(const gchar *doc_path, GError **error);

/* Lists all snapshots in the recovery directory, newest first.
 * Free with recovery_entries_free(). */
GList *recovery_scan(GError **error);
void recovery_entries_free(GList *entries);

/* Reads a snapshot back: returns the original document path in
 * doc_path_out and the saved text in text_out (both owned by caller).
 * For untitled snapshots doc_path_out is set to NULL. Returns TRUE on
 * success. */
gboolean recovery_read(const gchar *file_path, gchar **doc_path_out,
                       gchar **text_out, GError **error);

/* Writes an untitled-document snapshot. If existing_file_path is
 * non-NULL, atomically replaces that snapshot; otherwise creates a new
 * unique file. The resulting path is returned in file_path_out. */
gboolean recovery_write_untitled(const gchar *text,
                                 const gchar *existing_file_path,
                                 gchar **file_path_out, GError **error);

/* Removes a snapshot by its file path. Missing files are not an error. */
gboolean recovery_remove_file(const gchar *file_path, GError **error);

G_END_DECLS

#endif

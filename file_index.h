#ifndef DEVEDIT_FILE_INDEX_H
#define DEVEDIT_FILE_INDEX_H

#include <gio/gio.h>

/*
 * Collect regular files beneath root in bytewise path order. The caller owns
 * the array and its strings; unref the array to free both. This function is
 * synchronous and can be called from a worker thread.
 *
 * A zero max_files selects the default limit of 10,000. Hidden files and
 * directories are skipped unless include_hidden is TRUE. Symbolic links are
 * skipped. The scan also has depth and entry limits. If truncated is non-NULL,
 * it is set when a limit prevents a complete scan. Unreadable nested
 * directories are skipped. Root errors and cancellation return NULL.
 */
GPtrArray *dev_file_index_collect(const gchar *root, guint max_files,
                                 gboolean include_hidden,
                                 GCancellable *cancellable,
                                 gboolean *truncated, GError **error);

#endif

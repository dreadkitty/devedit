#ifndef DEVEDIT_BOOKMARKS_H
#define DEVEDIT_BOOKMARKS_H

#include <gtk/gtk.h>

typedef struct _DevBookmarks DevBookmarks;

DevBookmarks *dev_bookmarks_new(GtkTextBuffer *buffer);
void dev_bookmarks_free(DevBookmarks *bs);

/* Toggle a bookmark on the cursor's line. Returns TRUE when a bookmark was
 * added, FALSE when one was removed. */
gboolean dev_bookmarks_toggle(DevBookmarks *bs);

/* Move the cursor to the next (or previous) bookmark, wrapping around.
 * Returns FALSE when there are no bookmarks. */
gboolean dev_bookmarks_next(DevBookmarks *bs, gboolean forward);

/* Remove all bookmarks. */
void dev_bookmarks_clear(DevBookmarks *bs);

guint dev_bookmarks_count(DevBookmarks *bs);

/* Append the 1-based line numbers of all bookmarks to lines, sorted
 * ascending. lines may be NULL. */
void dev_bookmarks_lines(DevBookmarks *bs, GArray *lines);

#endif

#ifndef DEVEDIT_RECENT_H
#define DEVEDIT_RECENT_H

#include <glib.h>

#define DEV_MAX_RECENT 12

/* Number of entries currently stored. */
gint dev_recent_count(void);

/* Read-only access to the entries, most recent first. The array has
 * dev_recent_count() valid entries. */
const gchar * const *dev_recent_paths(void);

/* Add `path` to the front, removing any duplicate and evicting the
 * oldest entry beyond DEV_MAX_RECENT. Empty paths are ignored.
 * Does not persist; the caller saves preferences. */
void dev_recent_push(const char *path);

/* Remove all entries. Does not persist. */
void dev_recent_clear(void);

/* Load the [recent] files list from an opened key file. */
void dev_recent_load(GKeyFile *kf);

/* Write the [recent] files list into an opened key file. */
void dev_recent_save(GKeyFile *kf);

#endif

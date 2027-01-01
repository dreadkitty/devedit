#ifndef DEVEDIT_CLOSED_H
#define DEVEDIT_CLOSED_H

#include <glib.h>

#define DEV_MAX_CLOSED 20

/* Record a closed tab path: deduplicates, most recent first,
 * capped at DEV_MAX_CLOSED with the oldest evicted. NULL paths
 * are ignored. */
void dev_closed_push(const char *path);

/* Pop and return the most recently closed path (caller frees),
 * or NULL when the history is empty. */
gchar *dev_closed_pop(void);

/* Remove all entries. */
void dev_closed_clear(void);

/* Number of entries currently stored. */
guint dev_closed_count(void);

#endif

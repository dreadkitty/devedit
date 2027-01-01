#ifndef DEVEDIT_SESSION_H
#define DEVEDIT_SESSION_H

#include <glib.h>

#define DEV_MAX_SESSION 64

/* Number of stored entries. */
gint dev_session_count(void);

/* Entry accessors, valid for 0 <= i < dev_session_count().
 * Out-of-range indices return NULL / 0. */
const gchar *dev_session_path(gint i);
gint dev_session_line(gint i);
gint dev_session_flags(gint i);

/* Replace the stored session with `n` entries. Strings are copied;
 * lines and flags are stored as-is (may be NULL for defaults).
 * Empty paths are skipped; n is capped at DEV_MAX_SESSION. */
void dev_session_set(const gchar * const *paths, const gint *lines,
                     const gint *flags, guint n);

/* Remove all entries. */
void dev_session_clear(void);

/* Load the [session] group from an opened key file, replacing current
 * state. Missing lines/flags lists leave those values at 0. */
void dev_session_load(GKeyFile *kf);

/* Write the [session] group into an opened key file. */
void dev_session_save(GKeyFile *kf);

#endif

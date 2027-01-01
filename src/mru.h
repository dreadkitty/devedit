#ifndef DEVEDIT_MRU_H
#define DEVEDIT_MRU_H

#include <glib.h>

/* Most-recently-used tracking for tab switching.
 *
 * Items are opaque pointers (Doc * in the editor). The list head is the
 * most recently active item. A "cycle" lets the user walk deeper into
 * the MRU order with repeated requests inside a short time window;
 * ordinary activations reset the cycle.
 */
typedef struct {
    GList *items;      /* head = most recently used */
    guint depth;       /* browsed index while cycling */
    guint64 last_ms;   /* monotonic ms of the last cycle step */
    gboolean depth_valid;
} DevMru;

/* Record `item` as most recently used and end any active cycle. */
void dev_mru_touch(DevMru *mru, gpointer item);

/* Remove `item` entirely (e.g. its tab was closed). */
void dev_mru_forget(DevMru *mru, gpointer item);

/* Head item, or NULL when empty. */
gpointer dev_mru_head(const DevMru *mru);

/* TRUE while a cycle is active and within the idle window. */
gboolean dev_mru_cycling(const DevMru *mru, guint64 now_ms);

/* End any active cycle (Escape, click, focus change). */
void dev_mru_stop(DevMru *mru);

/* Step the cycle by `dir` (+1 deeper, -1 back) and return the item to
 * activate, or NULL when fewer than two items are tracked. A new cycle
 * starts at the head when idle for more than 1000 ms. */
gpointer dev_mru_cycle(DevMru *mru, gint dir, guint64 now_ms);

/* Drop all items and reset the cycle. */
void dev_mru_clear(DevMru *mru);

#endif

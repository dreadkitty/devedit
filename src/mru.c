#include "mru.h"

#define MRU_CYCLE_TIMEOUT_MS 1000u

void dev_mru_touch(DevMru *mru, gpointer item)
{
    if (item == NULL) return;
    mru->items = g_list_remove(mru->items, item);
    mru->items = g_list_prepend(mru->items, item);
    mru->depth_valid = FALSE;
}

void dev_mru_forget(DevMru *mru, gpointer item)
{
    if (item == NULL) return;
    GList *link = g_list_find(mru->items, item);
    if (link == NULL) return;

    mru->items = g_list_delete_link(mru->items, link);
    /* Removing any tab changes the order beneath an active cycle. Reset
     * instead of letting the saved depth silently point at another tab. */
    mru->depth = 0;
    mru->depth_valid = FALSE;
}

gpointer dev_mru_head(const DevMru *mru)
{
    return mru->items != NULL ? mru->items->data : NULL;
}

gboolean dev_mru_cycling(const DevMru *mru, guint64 now_ms)
{
    return mru->depth_valid && now_ms - mru->last_ms <= MRU_CYCLE_TIMEOUT_MS;
}

void dev_mru_stop(DevMru *mru)
{
    mru->depth_valid = FALSE;
}

gpointer dev_mru_cycle(DevMru *mru, gint dir, guint64 now_ms)
{
    guint len = g_list_length(mru->items);
    if (len < 2) return NULL;
    if (!dev_mru_cycling(mru, now_ms)) mru->depth = 0;
    if (dir >= 0)
        mru->depth = (mru->depth + 1) % len;
    else
        mru->depth = (mru->depth + len - 1) % len;
    mru->depth_valid = TRUE;
    mru->last_ms = now_ms;
    return g_list_nth_data(mru->items, mru->depth);
}

void dev_mru_clear(DevMru *mru)
{
    g_list_free(mru->items);
    mru->items = NULL;
    mru->depth = 0;
    mru->last_ms = 0;
    mru->depth_valid = FALSE;
}

#include "closed.h"

static GList *items = NULL;

void dev_closed_push(const char *path)
{
    if (path == NULL) return;
    for (GList *l = items; l != NULL; l = l->next)
        if (g_strcmp0(l->data, path) == 0) return;
    items = g_list_prepend(items, g_strdup(path));
    while (g_list_length(items) > DEV_MAX_CLOSED) {
        GList *last = g_list_last(items);
        g_free(last->data);
        items = g_list_delete_link(items, last);
    }
}

gchar *dev_closed_pop(void)
{
    if (items == NULL) return NULL;
    gchar *path = g_strdup(items->data);
    g_free(items->data);
    items = g_list_delete_link(items, items);
    return path;
}

void dev_closed_clear(void)
{
    g_list_free_full(items, g_free);
    items = NULL;
}

guint dev_closed_count(void)
{
    return g_list_length(items);
}

#include "recent.h"

static gchar *paths[DEV_MAX_RECENT];
static gint count = 0;

gint dev_recent_count(void)
{
    return count;
}

const gchar * const *dev_recent_paths(void)
{
    return (const gchar * const *)paths;
}

void dev_recent_push(const char *path)
{
    if (path == NULL || path[0] == 0) return;
    for (gint i = 0; i < count; i++) {
        if (g_strcmp0(paths[i], path) == 0) {
            g_free(paths[i]);
            for (gint j = i; j < count - 1; j++)
                paths[j] = paths[j + 1];
            count--;
            break;
        }
    }
    if (count >= DEV_MAX_RECENT) {
        g_free(paths[count - 1]);
        count--;
    }
    for (gint i = count; i > 0; i--)
        paths[i] = paths[i - 1];
    paths[0] = g_strdup(path);
    count++;
}

void dev_recent_clear(void)
{
    for (gint i = 0; i < count; i++) {
        g_free(paths[i]);
        paths[i] = NULL;
    }
    count = 0;
}

void dev_recent_load(GKeyFile *kf)
{
    /* Loading represents a complete persisted snapshot, not an append. */
    dev_recent_clear();
    gsize n = 0;
    g_auto(GStrv) list = g_key_file_get_string_list(kf, "recent", "files", &n, NULL);
    if (list != NULL) {
        for (gsize i = 0; i < n && count < DEV_MAX_RECENT; i++) {
            if (list[i] != NULL && list[i][0] != 0)
                paths[count++] = g_strdup(list[i]);
        }
    }
}

void dev_recent_save(GKeyFile *kf)
{
    g_key_file_set_string_list(kf, "recent", "files",
                               (const gchar * const *)paths, (gsize)count);
}

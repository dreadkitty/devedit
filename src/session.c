#include "session.h"

static gchar *paths[DEV_MAX_SESSION];
static gint lines[DEV_MAX_SESSION];
static gint flags[DEV_MAX_SESSION];
static gint count = 0;

gint dev_session_count(void)
{
    return count;
}

const gchar *dev_session_path(gint i)
{
    return (i >= 0 && i < count) ? paths[i] : NULL;
}

gint dev_session_line(gint i)
{
    return (i >= 0 && i < count) ? lines[i] : 0;
}

gint dev_session_flags(gint i)
{
    return (i >= 0 && i < count) ? flags[i] : 0;
}

void dev_session_clear(void)
{
    for (gint i = 0; i < DEV_MAX_SESSION; i++) {
        g_free(paths[i]);
        paths[i] = NULL;
        lines[i] = 0;
        flags[i] = 0;
    }
    count = 0;
}

void dev_session_set(const gchar * const *sp, const gint *sl,
                     const gint *sf, guint n)
{
    dev_session_clear();
    if (n > DEV_MAX_SESSION) n = DEV_MAX_SESSION;
    for (guint i = 0; i < n; i++) {
        if (sp[i] == NULL || sp[i][0] == 0) continue;
        paths[count] = g_strdup(sp[i]);
        lines[count] = sl != NULL ? sl[i] : 0;
        flags[count] = sf != NULL ? sf[i] : 0;
        count++;
    }
}

void dev_session_load(GKeyFile *kf)
{
    dev_session_clear();
    gsize n = 0;
    g_auto(GStrv) flist = g_key_file_get_string_list(kf, "session", "files", &n, NULL);
    if (flist != NULL) {
        for (gsize i = 0; i < n && count < DEV_MAX_SESSION; i++) {
            if (flist[i] != NULL && flist[i][0] != 0) {
                paths[count] = g_strdup(flist[i]);
                lines[count] = 0;
                flags[count] = 0;
                count++;
            }
        }
    }
    gsize ln = 0;
    g_auto(GStrv) llist = g_key_file_get_string_list(kf, "session", "lines", &ln, NULL);
    if (llist != NULL) {
        for (gsize i = 0; i < ln && i < (gsize)count; i++)
            lines[i] = (gint)g_ascii_strtoll(llist[i], NULL, 10);
    }
    gsize fn = 0;
    g_auto(GStrv) fflist = g_key_file_get_string_list(kf, "session", "flags", &fn, NULL);
    if (fflist != NULL) {
        for (gsize i = 0; i < fn && i < (gsize)count; i++)
            flags[i] = (gint)g_ascii_strtoll(fflist[i], NULL, 10);
    }
}

void dev_session_save(GKeyFile *kf)
{
    g_key_file_set_string_list(kf, "session", "files",
                               (const gchar * const *)paths, (gsize)count);
    g_auto(GStrv) line_list = g_new0(gchar *, count + 1);
    for (gint i = 0; i < count; i++)
        line_list[i] = g_strdup_printf("%d", lines[i]);
    g_key_file_set_string_list(kf, "session", "lines",
                               (const gchar * const *)line_list, (gsize)count);
    g_auto(GStrv) flag_list = g_new0(gchar *, count + 1);
    for (gint i = 0; i < count; i++)
        flag_list[i] = g_strdup_printf("%d", flags[i]);
    g_key_file_set_string_list(kf, "session", "flags",
                               (const gchar * const *)flag_list, (gsize)count);
}

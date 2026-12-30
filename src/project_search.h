#ifndef DEVEDIT_PROJECT_SEARCH_H
#define DEVEDIT_PROJECT_SEARCH_H

#include <gtk/gtk.h>

/* The path is valid during the callback. Lines start at 1. */
typedef void (*DevEditProjectSearchOpen)(const gchar *path, gint line,
                                        gpointer user_data);

/* A snapshot of a named, possibly unsaved, open document. */
typedef struct {
    const gchar *path;
    const gchar *text;
} DevEditProjectSearchSnapshot;

GtkWidget *devedit_project_search_new(DevEditProjectSearchOpen callback,
                                     gpointer user_data);
void devedit_project_search_set_root(GtkWidget *panel, const gchar *root);
/* Copies the supplied paths and UTF-8 text. NULL paths are ignored. */
void devedit_project_search_set_snapshots(GtkWidget *panel,
                                         const DevEditProjectSearchSnapshot *snapshots,
                                         gsize count);
void devedit_project_search_focus(GtkWidget *panel);

#endif

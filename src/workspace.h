#ifndef DEVEDIT_WORKSPACE_H
#define DEVEDIT_WORKSPACE_H

#include <gtk/gtk.h>

typedef struct WorkspaceExplorer WorkspaceExplorer;
typedef void (*WorkspaceOpenFileFunc)(const gchar *path, gpointer user_data);
typedef void (*WorkspaceRootChangedFunc)(const gchar *root, gpointer user_data);

/* The explorer owns its widget. Attach it to a container as usual, then free
 * the explorer when the application no longer needs it. Callback paths are
 * borrowed and remain valid only for the duration of the callback. */
WorkspaceExplorer *workspace_explorer_new(WorkspaceOpenFileFunc open_file,
                                         WorkspaceRootChangedFunc root_changed,
                                         gpointer user_data);
GtkWidget *workspace_explorer_widget(WorkspaceExplorer *explorer);
void workspace_explorer_set_root(WorkspaceExplorer *explorer, const gchar *root);
const gchar *workspace_explorer_get_root(WorkspaceExplorer *explorer);
void workspace_explorer_refresh(WorkspaceExplorer *explorer);
void workspace_explorer_reveal(WorkspaceExplorer *explorer, const gchar *path);
void workspace_explorer_free(WorkspaceExplorer *explorer);

#endif

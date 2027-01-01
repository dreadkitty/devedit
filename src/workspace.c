#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif

#include "workspace.h"

#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>

enum {
    COL_NAME,
    COL_PATH,
    COL_ICON,
    COL_DIRECTORY,
    COL_LOADED,
    N_COLUMNS
};

struct WorkspaceExplorer {
    GtkWidget *box;
    GtkWidget *stack;
    GtkWidget *tree;
    GtkWidget *hidden_button;
    GtkTreeStore *store;
    gchar *root;
    gboolean show_hidden;
    WorkspaceOpenFileFunc open_file;
    WorkspaceRootChangedFunc root_changed;
    gpointer user_data;
};

typedef struct {
    gchar *name;
    gchar *display_name;
    gboolean directory;
} Entry;

static void entry_free(gpointer data)
{
    Entry *entry = data;
    g_free(entry->name);
    g_free(entry->display_name);
    g_free(entry);
}

static gint entry_compare(gconstpointer a, gconstpointer b)
{
    const Entry *left = *(Entry *const *)a;
    const Entry *right = *(Entry *const *)b;
    if (left->directory != right->directory)
        return left->directory ? -1 : 1;
    gint result = g_utf8_collate(left->display_name, right->display_name);
    return result != 0 ? result : strcmp(left->name, right->name);
}

static void append_entry(WorkspaceExplorer *explorer, GtkTreeIter *parent,
                         const gchar *path, const gchar *name,
                         gboolean directory, GtkTreeIter *result)
{
    GtkTreeIter iter;
    gtk_tree_store_append(explorer->store, &iter, parent);
    gtk_tree_store_set(explorer->store, &iter,
        COL_NAME, name,
        COL_PATH, path,
        COL_ICON, directory ? "folder-symbolic" : "text-x-generic-symbolic",
        COL_DIRECTORY, directory, COL_LOADED, !directory, -1);
    if (directory) {
        /* A placeholder gives the row an expander until it is opened. */
        GtkTreeIter placeholder;
        gtk_tree_store_append(explorer->store, &placeholder, &iter);
        gtk_tree_store_set(explorer->store, &placeholder, COL_NAME, "", -1);
    }
    if (result != NULL) *result = iter;
}

static void load_directory(WorkspaceExplorer *explorer, GtkTreeIter *iter)
{
    gboolean loaded = FALSE;
    gchar *path = NULL;
    gtk_tree_model_get(GTK_TREE_MODEL(explorer->store), iter,
                       COL_LOADED, &loaded, COL_PATH, &path, -1);
    if (loaded || path == NULL) {
        g_free(path);
        return;
    }
    gtk_tree_store_set(explorer->store, iter, COL_LOADED, TRUE, -1);
    GtkTreeIter child;
    while (gtk_tree_model_iter_children(GTK_TREE_MODEL(explorer->store), &child, iter))
        gtk_tree_store_remove(explorer->store, &child);

    GDir *dir = g_dir_open(path, 0, NULL);
    if (dir != NULL) {
        GPtrArray *entries = g_ptr_array_new_with_free_func(entry_free);
        const gchar *name;
        while ((name = g_dir_read_name(dir)) != NULL) {
            if (!explorer->show_hidden && name[0] == '.') continue;
            g_autofree gchar *full = g_build_filename(path, name, NULL);
            /* Keep links as files to avoid traversing a directory cycle. */
            gboolean link = g_file_test(full, G_FILE_TEST_IS_SYMLINK);
            gboolean directory = !link && g_file_test(full, G_FILE_TEST_IS_DIR);
            if (!directory && !link && !g_file_test(full, G_FILE_TEST_IS_REGULAR))
                continue;
            Entry *entry = g_new0(Entry, 1);
            entry->name = g_strdup(name);
            entry->display_name = g_filename_display_name(name);
            entry->directory = directory;
            g_ptr_array_add(entries, entry);
        }
        g_dir_close(dir);
        g_ptr_array_sort(entries, entry_compare);
        for (guint i = 0; i < entries->len; i++) {
            Entry *entry = g_ptr_array_index(entries, i);
            g_autofree gchar *full = g_build_filename(path, entry->name, NULL);
            append_entry(explorer, iter, full, entry->display_name,
                         entry->directory, NULL);
        }
        g_ptr_array_unref(entries);
    }
    g_free(path);
}

static gboolean on_test_expand(GtkTreeView *tree, GtkTreeIter *iter,
                               GtkTreePath *path, gpointer data)
{
    (void)tree;
    (void)path;
    load_directory(data, iter);
    return FALSE;
}

static void on_row_activated(GtkTreeView *tree, GtkTreePath *path,
                             GtkTreeViewColumn *column, gpointer data)
{
    (void)column;
    WorkspaceExplorer *explorer = data;
    GtkTreeIter iter;
    if (!gtk_tree_model_get_iter(GTK_TREE_MODEL(explorer->store), &iter, path))
        return;
    gboolean directory = FALSE;
    gchar *file = NULL;
    gtk_tree_model_get(GTK_TREE_MODEL(explorer->store), &iter,
                       COL_DIRECTORY, &directory, COL_PATH, &file, -1);
    if (directory) {
        if (gtk_tree_view_row_expanded(tree, path))
            gtk_tree_view_collapse_row(tree, path);
        else
            gtk_tree_view_expand_row(tree, path, FALSE);
    } else if (file != NULL && explorer->open_file != NULL) {
        explorer->open_file(file, explorer->user_data);
    }
    g_free(file);
}

static void populate_root(WorkspaceExplorer *explorer)
{
    gtk_tree_store_clear(explorer->store);
    if (explorer->root == NULL) {
        gtk_stack_set_visible_child_name(GTK_STACK(explorer->stack), "empty");
        return;
    }
    g_autofree gchar *base = g_path_get_basename(explorer->root);
    g_autofree gchar *display = g_filename_display_name(base);
    GtkTreeIter iter;
    append_entry(explorer, NULL, explorer->root, display, TRUE, &iter);
    load_directory(explorer, &iter);
    GtkTreePath *path = gtk_tree_model_get_path(GTK_TREE_MODEL(explorer->store), &iter);
    gtk_tree_view_expand_row(GTK_TREE_VIEW(explorer->tree), path, FALSE);
    gtk_tree_path_free(path);
    gtk_stack_set_visible_child_name(GTK_STACK(explorer->stack), "tree");
    gtk_widget_set_tooltip_text(explorer->tree, explorer->root);
}

static void on_open_folder(GtkButton *button, gpointer data)
{
    (void)button;
    WorkspaceExplorer *explorer = data;
    GtkWidget *top = gtk_widget_get_toplevel(explorer->box);
    GtkWidget *dialog = gtk_file_chooser_dialog_new("Open Workspace Folder",
        GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL,
        GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, NULL);
    if (explorer->root != NULL)
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dialog), explorer->root);
    gchar *root = NULL;
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT)
        root = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
    gtk_widget_destroy(dialog);
    if (root != NULL) {
        workspace_explorer_set_root(explorer, root);
        g_free(root);
    }
}

static void on_refresh(GtkButton *button, gpointer data)
{
    (void)button;
    workspace_explorer_refresh(data);
}

static void on_hidden(GtkToggleButton *button, gpointer data)
{
    WorkspaceExplorer *explorer = data;
    explorer->show_hidden = gtk_toggle_button_get_active(button);
    gtk_widget_set_tooltip_text(GTK_WIDGET(button),
        explorer->show_hidden ? "Hide hidden files" : "Show hidden files");
    workspace_explorer_refresh(explorer);
}

static GtkWidget *icon_button(const gchar *icon, const gchar *tooltip)
{
    GtkWidget *button = gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_MENU);
    gtk_button_set_relief(GTK_BUTTON(button), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(button, tooltip);
    atk_object_set_name(gtk_widget_get_accessible(button), tooltip);
    gtk_widget_set_focus_on_click(button, FALSE);
    return button;
}

WorkspaceExplorer *workspace_explorer_new(WorkspaceOpenFileFunc open_file,
                                         WorkspaceRootChangedFunc root_changed,
                                         gpointer user_data)
{
    WorkspaceExplorer *explorer = g_new0(WorkspaceExplorer, 1);
    explorer->open_file = open_file;
    explorer->root_changed = root_changed;
    explorer->user_data = user_data;
    explorer->box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    g_object_ref_sink(explorer->box);
    gtk_style_context_add_class(gtk_widget_get_style_context(explorer->box),
                                "workspace-explorer");
    gtk_style_context_add_class(gtk_widget_get_style_context(explorer->box),
                                "devedit-explorer");

    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(header), "explorer-header");
    gtk_widget_set_margin_start(header, 10);
    gtk_widget_set_margin_end(header, 6);
    gtk_widget_set_margin_top(header, 4);
    gtk_widget_set_margin_bottom(header, 4);
    GtkWidget *title = gtk_label_new("EXPLORER");
    gtk_style_context_add_class(gtk_widget_get_style_context(title), "explorer-title");
    gtk_widget_set_halign(title, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(header), title, TRUE, TRUE, 0);
    GtkWidget *open = icon_button("folder-open-symbolic", "Open workspace folder");
    GtkWidget *refresh = icon_button("view-refresh-symbolic", "Refresh Explorer");
    explorer->hidden_button = gtk_toggle_button_new();
    gtk_button_set_image(GTK_BUTTON(explorer->hidden_button),
        gtk_image_new_from_icon_name("view-reveal-symbolic", GTK_ICON_SIZE_MENU));
    gtk_button_set_relief(GTK_BUTTON(explorer->hidden_button), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(explorer->hidden_button, "Show hidden files");
    atk_object_set_name(gtk_widget_get_accessible(explorer->hidden_button),
                        "Toggle hidden files");
    gtk_widget_set_focus_on_click(explorer->hidden_button, FALSE);
    gtk_box_pack_start(GTK_BOX(header), open, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), refresh, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(header), explorer->hidden_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(explorer->box), header, FALSE, FALSE, 0);
    g_signal_connect(open, "clicked", G_CALLBACK(on_open_folder), explorer);
    g_signal_connect(refresh, "clicked", G_CALLBACK(on_refresh), explorer);
    g_signal_connect(explorer->hidden_button, "toggled", G_CALLBACK(on_hidden), explorer);

    explorer->stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(explorer->stack), GTK_STACK_TRANSITION_TYPE_NONE);
    GtkWidget *empty = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(empty, 18);
    gtk_widget_set_margin_end(empty, 18);
    gtk_widget_set_margin_top(empty, 28);
    gtk_widget_set_margin_bottom(empty, 28);
    gtk_widget_set_halign(empty, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(empty, GTK_ALIGN_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(empty), "workspace-empty");

    GtkWidget *empty_icon = gtk_image_new_from_icon_name(
        "folder-open-symbolic", GTK_ICON_SIZE_DIALOG);
    gtk_widget_set_halign(empty_icon, GTK_ALIGN_CENTER);
    gtk_widget_set_opacity(empty_icon, 0.72);
    GtkWidget *empty_title = gtk_label_new("No workspace open");
    gtk_widget_set_halign(empty_title, GTK_ALIGN_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(empty_title),
                                "workspace-empty-title");
    GtkWidget *hint = gtk_label_new(
        "Open a folder to browse files and work across your project.");
    gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(hint), 32);
    gtk_label_set_justify(GTK_LABEL(hint), GTK_JUSTIFY_CENTER);
    gtk_widget_set_halign(hint, GTK_ALIGN_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(hint),
                                "workspace-empty-hint");
    GtkWidget *open_empty = gtk_button_new_with_label("Open Folder");
    gtk_button_set_image(GTK_BUTTON(open_empty),
        gtk_image_new_from_icon_name("folder-open-symbolic", GTK_ICON_SIZE_BUTTON));
    gtk_button_set_always_show_image(GTK_BUTTON(open_empty), TRUE);
    gtk_widget_set_halign(open_empty, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(open_empty, "Choose a folder as your workspace");
    atk_object_set_name(gtk_widget_get_accessible(open_empty), "Open workspace folder");
    gtk_box_pack_start(GTK_BOX(empty), empty_icon, FALSE, FALSE, 4);
    gtk_box_pack_start(GTK_BOX(empty), empty_title, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(empty), hint, FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(empty), open_empty, FALSE, FALSE, 6);
    g_signal_connect(open_empty, "clicked", G_CALLBACK(on_open_folder), explorer);
    gtk_stack_add_named(GTK_STACK(explorer->stack), empty, "empty");

    explorer->store = gtk_tree_store_new(N_COLUMNS, G_TYPE_STRING, G_TYPE_STRING,
                                         G_TYPE_STRING, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN);
    explorer->tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(explorer->store));
    gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(explorer->tree), FALSE);
    gtk_tree_view_set_activate_on_single_click(GTK_TREE_VIEW(explorer->tree), TRUE);
    GtkTreeViewColumn *column = gtk_tree_view_column_new();
    GtkCellRenderer *icon = gtk_cell_renderer_pixbuf_new();
    GtkCellRenderer *text = gtk_cell_renderer_text_new();
    gtk_tree_view_column_pack_start(column, icon, FALSE);
    gtk_tree_view_column_add_attribute(column, icon, "icon-name", COL_ICON);
    gtk_tree_view_column_pack_start(column, text, TRUE);
    gtk_tree_view_column_add_attribute(column, text, "text", COL_NAME);
    g_object_set(text, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(explorer->tree), column);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scroll), explorer->tree);
    gtk_stack_add_named(GTK_STACK(explorer->stack), scroll, "tree");
    gtk_stack_set_visible_child_name(GTK_STACK(explorer->stack), "empty");
    gtk_box_pack_start(GTK_BOX(explorer->box), explorer->stack, TRUE, TRUE, 0);
    g_signal_connect(explorer->tree, "test-expand-row", G_CALLBACK(on_test_expand), explorer);
    g_signal_connect(explorer->tree, "row-activated", G_CALLBACK(on_row_activated), explorer);
    gtk_widget_show_all(explorer->box);
    return explorer;
}

GtkWidget *workspace_explorer_widget(WorkspaceExplorer *explorer)
{
    return explorer != NULL ? explorer->box : NULL;
}

void workspace_explorer_set_root(WorkspaceExplorer *explorer, const gchar *root)
{
    if (explorer == NULL) return;
    g_autofree gchar *canonical = root != NULL && *root != '\0'
        ? g_canonicalize_filename(root, NULL) : NULL;
    if (canonical != NULL) {
        GStatBuf st;
        /* Keep the explorer's root policy aligned with the file index: never
         * accept a symlink as the workspace boundary. */
        if (g_lstat(canonical, &st) != 0 || !S_ISDIR(st.st_mode)) return;
    }
    if (g_strcmp0(explorer->root, canonical) == 0) return;
    g_free(explorer->root);
    explorer->root = g_steal_pointer(&canonical);
    populate_root(explorer);
    if (explorer->root_changed != NULL)
        explorer->root_changed(explorer->root, explorer->user_data);
}

const gchar *workspace_explorer_get_root(WorkspaceExplorer *explorer)
{
    return explorer != NULL ? explorer->root : NULL;
}

void workspace_explorer_refresh(WorkspaceExplorer *explorer)
{
    if (explorer != NULL) populate_root(explorer);
}

void workspace_explorer_reveal(WorkspaceExplorer *explorer, const gchar *path)
{
    if (explorer == NULL || explorer->root == NULL || path == NULL) return;
    g_autofree gchar *canonical = g_canonicalize_filename(path, NULL);
    g_autofree gchar *prefix = g_strconcat(explorer->root,
        g_str_has_suffix(explorer->root, G_DIR_SEPARATOR_S) ? "" : G_DIR_SEPARATOR_S, NULL);
    if (g_strcmp0(canonical, explorer->root) != 0 &&
        !g_str_has_prefix(canonical, prefix)) return;
    GtkTreeIter iter;
    if (!gtk_tree_model_get_iter_first(GTK_TREE_MODEL(explorer->store), &iter)) return;
    const gchar *relative = g_strcmp0(canonical, explorer->root) == 0
        ? "" : canonical + strlen(prefix);
    g_auto(GStrv) parts = g_strsplit(relative, G_DIR_SEPARATOR_S, -1);
    for (gsize i = 0; parts[i] != NULL && *parts[i] != '\0'; i++) {
        load_directory(explorer, &iter);
        GtkTreeIter child;
        if (!gtk_tree_model_iter_children(GTK_TREE_MODEL(explorer->store), &child, &iter))
            return;
        gboolean found = FALSE;
        g_autofree gchar *wanted = NULL;
        if (i == 0)
            wanted = g_build_filename(explorer->root, parts[i], NULL);
        else {
            g_autofree gchar *parent = NULL;
            gtk_tree_model_get(GTK_TREE_MODEL(explorer->store), &iter, COL_PATH, &parent, -1);
            wanted = g_build_filename(parent, parts[i], NULL);
        }
        do {
            g_autofree gchar *candidate = NULL;
            gtk_tree_model_get(GTK_TREE_MODEL(explorer->store), &child, COL_PATH, &candidate, -1);
            if (g_strcmp0(candidate, wanted) == 0) {
                iter = child;
                found = TRUE;
                break;
            }
        } while (gtk_tree_model_iter_next(GTK_TREE_MODEL(explorer->store), &child));
        if (!found) return;
    }
    GtkTreePath *tree_path = gtk_tree_model_get_path(GTK_TREE_MODEL(explorer->store), &iter);
    gtk_tree_view_expand_to_path(GTK_TREE_VIEW(explorer->tree), tree_path);
    gtk_tree_selection_select_path(gtk_tree_view_get_selection(GTK_TREE_VIEW(explorer->tree)),
                                    tree_path);
    gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(explorer->tree), tree_path, NULL, FALSE, 0, 0);
    gtk_tree_path_free(tree_path);
}

void workspace_explorer_free(WorkspaceExplorer *explorer)
{
    if (explorer == NULL) return;
    gtk_widget_destroy(explorer->box);
    g_object_unref(explorer->box);
    g_object_unref(explorer->store);
    g_free(explorer->root);
    g_free(explorer);
}

#define _POSIX_C_SOURCE 200809L

#include <gtk/gtk.h>
#include <glib/gstdio.h>
#include <unistd.h>

#include <unistd.h>

#include "workspace.h"

static gint failures = 0;

#define CHECK(cond, msg) G_STMT_START { \
    if (!(cond)) { g_printerr("[FAIL] %s\n", msg); failures++; } \
} G_STMT_END

static void test_workspace_root_policy(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree gchar *base = g_dir_make_tmp("devedit-workspace-test-XXXXXX", &error);
    CHECK(base != NULL, "create temporary workspace");
    if (base == NULL) return;

    g_autofree gchar *target = g_build_filename(base, "target", NULL);
    g_autofree gchar *link = g_build_filename(base, "workspace-link", NULL);
    CHECK(g_mkdir(target, 0700) == 0, "create target directory");
    CHECK(symlink(target, link) == 0, "create directory symlink");

    WorkspaceExplorer *explorer = workspace_explorer_new(NULL, NULL, NULL);
    CHECK(explorer != NULL, "create workspace explorer");
    if (explorer != NULL) {
        workspace_explorer_set_root(explorer, link);
        CHECK(workspace_explorer_get_root(explorer) == NULL,
              "reject symlink workspace root");

        workspace_explorer_set_root(explorer, target);
        CHECK(g_strcmp0(workspace_explorer_get_root(explorer), target) == 0,
              "accept a real directory as workspace root");
        workspace_explorer_free(explorer);
    }

    g_unlink(link);
    g_rmdir(target);
    g_rmdir(base);
}

static GtkWidget *find_tree(GtkWidget *root)
{
    if (root == NULL) return NULL;
    if (GTK_IS_TREE_VIEW(root)) return root;
    if (!GTK_IS_CONTAINER(root)) return NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(root));
    GtkWidget *found = NULL;
    for (GList *l = children; l != NULL; l = l->next) {
        found = find_tree(l->data);
        if (found != NULL) break;
    }
    g_list_free(children);
    return found;
}

/* COL_PATH is column index 1 in the explorer's private tree store. */
static gchar *selected_path(GtkWidget *tree)
{
    GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(tree));
    GList *rows = gtk_tree_selection_get_selected_rows(sel, NULL);
    gchar *result = NULL;
    if (rows != NULL) {
        GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(tree));
        GtkTreeIter it;
        if (gtk_tree_model_get_iter(model, &it, rows->data))
            gtk_tree_model_get(model, &it, 1, &result, -1);
        g_list_free_full(rows, (GDestroyNotify)gtk_tree_path_free);
    }
    return result;
}

static void test_reveal_and_root_edges(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree gchar *base = g_dir_make_tmp("devedit-reveal-test-XXXXXX", &error);
    CHECK(base != NULL, "create temporary workspace");
    if (base == NULL) return;
    g_autofree gchar *outside = g_dir_make_tmp("devedit-outside-XXXXXX", &error);
    CHECK(outside != NULL, "create outside directory");
    if (outside == NULL) return;

    g_autofree gchar *sub = g_build_filename(base, "sub", NULL);
    g_autofree gchar *hidden = g_build_filename(base, ".hidden", NULL);
    g_autofree gchar *top = g_build_filename(base, "top.txt", NULL);
    g_autofree gchar *inner = g_build_filename(sub, "inner.txt", NULL);
    g_autofree gchar *hidden_file = g_build_filename(hidden, "inside.txt", NULL);
    g_autofree gchar *outside_file = g_build_filename(outside, "outside.txt", NULL);
    CHECK(g_mkdir(sub, 0700) == 0, "create subdir");
    CHECK(g_mkdir(hidden, 0700) == 0, "create hidden dir");
    CHECK(g_file_set_contents(top, "top\n", -1, &error), "write top.txt");
    CHECK(g_file_set_contents(inner, "inner\n", -1, &error), "write inner.txt");
    CHECK(g_file_set_contents(hidden_file, "hidden\n", -1, &error), "write hidden file");
    CHECK(g_file_set_contents(outside_file, "outside\n", -1, &error), "write outside file");

    WorkspaceExplorer *explorer = workspace_explorer_new(NULL, NULL, NULL);
    CHECK(explorer != NULL, "create workspace explorer");
    if (explorer == NULL) return;
    workspace_explorer_set_root(explorer, base);
    CHECK(g_strcmp0(workspace_explorer_get_root(explorer), base) == 0,
          "accept real directory root");

    GtkWidget *box = workspace_explorer_widget(explorer);
    GtkWidget *tree = find_tree(box);
    CHECK(tree != NULL, "find explorer tree view");

    workspace_explorer_reveal(explorer, top);
    g_autofree gchar *sel = selected_path(tree);
    CHECK(g_strcmp0(sel, top) == 0, "reveal selects a file in the root");
    g_clear_pointer(&sel, g_free);

    workspace_explorer_reveal(explorer, inner);
    sel = selected_path(tree);
    CHECK(g_strcmp0(sel, inner) == 0, "reveal expands into a subdirectory");
    g_clear_pointer(&sel, g_free);

    workspace_explorer_reveal(explorer, outside_file);
    sel = selected_path(tree);
    CHECK(g_strcmp0(sel, inner) == 0, "reveal outside the root changes nothing");
    g_clear_pointer(&sel, g_free);

    workspace_explorer_reveal(explorer, hidden_file);
    sel = selected_path(tree);
    CHECK(g_strcmp0(sel, inner) == 0, "reveal into hidden dir is a no-op when hidden is off");
    g_clear_pointer(&sel, g_free);

    workspace_explorer_set_root(explorer, top);
    CHECK(g_strcmp0(workspace_explorer_get_root(explorer), base) == 0,
          "reject a regular file as workspace root");

    workspace_explorer_free(explorer);
    g_unlink(top);
    g_unlink(inner);
    g_unlink(hidden_file);
    g_unlink(outside_file);
    g_rmdir(sub);
    g_rmdir(hidden);
    g_rmdir(base);
    g_rmdir(outside);
}

int main(int argc, char **argv)
{
    if (!gtk_init_check(&argc, &argv)) return 77;
    test_workspace_root_policy();
    test_reveal_and_root_edges();
    if (failures == 0) g_print("workspace: all tests passed\n");
    return failures == 0 ? 0 : 1;
}

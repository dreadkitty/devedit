#define _POSIX_C_SOURCE 200809L

#include <gtk/gtk.h>
#include <unistd.h>
#include <glib/gstdio.h>

#include <string.h>

#include "project_search.h"

static gint failures = 0;

#define CHECK(cond, msg) G_STMT_START { \
    if (!(cond)) { g_printerr("  [FAIL] %s\n", msg); failures++; } \
} G_STMT_END

static GtkWidget *find_by_type(GtkWidget *root, GType type)
{
    if (root == NULL) return NULL;
    if (G_TYPE_CHECK_INSTANCE_TYPE(root, type)) return root;
    if (!GTK_IS_CONTAINER(root)) return NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(root));
    GtkWidget *found = NULL;
    for (GList *l = children; l != NULL; l = l->next) {
        found = find_by_type(l->data, type);
        if (found != NULL) break;
    }
    g_list_free(children);
    return found;
}

static GtkWidget *find_status(GtkWidget *panel);

static GtkWidget *find_toggle_by_label(GtkWidget *root, const gchar *label)
{
    if (root == NULL) return NULL;
    if (GTK_IS_TOGGLE_BUTTON(root) &&
        g_strcmp0(gtk_button_get_label(GTK_BUTTON(root)), label) == 0)
        return root;
    if (!GTK_IS_CONTAINER(root)) return NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(root));
    GtkWidget *found = NULL;
    for (GList *l = children; l != NULL; l = l->next) {
        found = find_toggle_by_label(l->data, label);
        if (found != NULL) break;
    }
    g_list_free(children);
    return found;
}

static gboolean wait_for_error(GtkWidget *panel)
{
    GtkWidget *status = find_status(panel);
    for (guint i = 0; i < 100; i++) {
        while (g_main_context_pending(NULL))
            g_main_context_iteration(NULL, FALSE);
        if (status != NULL) {
            const gchar *t = gtk_label_get_text(GTK_LABEL(status));
            if (t != NULL && strstr(t, "Invalid regular expression") != NULL)
                return TRUE;
        }
        g_usleep(50000);
    }
    return FALSE;
}

static GtkWidget *find_status(GtkWidget *panel)
{
    GList *children = gtk_container_get_children(GTK_CONTAINER(panel));
    GtkWidget *status = NULL;
    for (GList *l = children; l != NULL; l = l->next) {
        if (GTK_IS_LABEL(l->data)) {
            const gchar *t = gtk_label_get_text(GTK_LABEL(l->data));
            if (g_strcmp0(t, "SEARCH WORKSPACE") != 0) status = l->data;
        }
    }
    g_list_free(children);
    return status;
}

static gboolean wait_for_results(GtkWidget *panel)
{
    GtkWidget *status = find_status(panel);
    for (guint i = 0; i < 100; i++) {
        while (g_main_context_pending(NULL))
            g_main_context_iteration(NULL, FALSE);
        if (status != NULL) {
            const gchar *t = gtk_label_get_text(GTK_LABEL(status));
            if (t != NULL && (strstr(t, "lines in") != NULL ||
                              strstr(t, "No matches") != NULL))
                return TRUE;
        }
        g_usleep(50000);
    }
    return FALSE;
}

static guint count_top_rows(GtkTreeModel *model)
{
    GtkTreeIter it;
    guint n = 0;
    if (gtk_tree_model_get_iter_first(model, &it)) {
        n = 1;
        while (gtk_tree_model_iter_next(model, &it)) n++;
    }
    return n;
}

static guint count_match_rows(GtkTreeModel *model)
{
    guint total = 0;
    GtkTreeIter parent;
    if (gtk_tree_model_get_iter_first(model, &parent)) {
        do {
            GtkTreeIter child;
            if (gtk_tree_model_iter_children(model, &child, &parent)) {
                total++;
                while (gtk_tree_model_iter_next(model, &child)) total++;
            }
        } while (gtk_tree_model_iter_next(model, &parent));
    }
    return total;
}

static void test_search(void)
{
    g_autoptr(GError) error = NULL;
    gchar *dir = g_dir_make_tmp("devedit-ps-test-XXXXXX", &error);
    CHECK(dir != NULL, "create temp dir");
    if (dir == NULL) return;
    g_autofree gchar *sub = g_build_filename(dir, "sub", NULL);
    g_autofree gchar *f1 = g_build_filename(dir, "a.txt", NULL);
    g_autofree gchar *f2 = g_build_filename(sub, "b.txt", NULL);
    g_autofree gchar *link = g_build_filename(dir, "workspace-link", NULL);
    CHECK(g_mkdir_with_parents(sub, 0700) == 0, "create subdir");
    CHECK(g_file_set_contents(f1, "hello world\nfoo bar\n", -1, &error),
          "write a.txt");
    CHECK(g_file_set_contents(f2, "hello again\n", -1, &error), "write b.txt");
    CHECK(symlink(dir, link) == 0, "create workspace-root symlink");

    GtkWidget *panel = devedit_project_search_new(NULL, NULL);
    g_object_ref_sink(panel);
    devedit_project_search_set_root(panel, link);
    GtkWidget *initial_status = find_status(panel);
    CHECK(initial_status != NULL &&
          strstr(gtk_label_get_text(GTK_LABEL(initial_status)), "Open a folder to search") != NULL,
          "reject symlink workspace root");
    devedit_project_search_set_root(panel, dir);
    /* Rejecting an invalid replacement must preserve the active workspace. */
    devedit_project_search_set_root(panel, link);
    GtkWidget *entry = find_by_type(panel, GTK_TYPE_ENTRY);
    CHECK(entry != NULL, "find search entry");
    gtk_entry_set_text(GTK_ENTRY(entry), "hello");
    CHECK(wait_for_results(panel), "search completed");

    GtkWidget *tree = find_by_type(panel, GTK_TYPE_TREE_VIEW);
    CHECK(tree != NULL, "find results tree");
    if (tree != NULL) {
        GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(tree));
        CHECK(count_top_rows(model) == 2, "matches grouped into two files");
        CHECK(count_match_rows(model) == 2, "two matching lines found");
    }

    GtkWidget *case_btn = find_by_type(panel, GTK_TYPE_TOGGLE_BUTTON);
    CHECK(case_btn != NULL, "find match-case toggle");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(case_btn), TRUE);
    gtk_entry_set_text(GTK_ENTRY(entry), "Hello");
    CHECK(wait_for_results(panel), "case-sensitive search completed");
    GtkWidget *status = find_status(panel);
    CHECK(status != NULL &&
          strstr(gtk_label_get_text(GTK_LABEL(status)), "No matches") != NULL,
          "case-sensitive search finds no matches");

    GtkWidget *regex_btn = find_toggle_by_label(panel, ".*");
    CHECK(regex_btn != NULL, "find regex toggle");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(regex_btn), TRUE);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(case_btn), FALSE);
    gtk_entry_set_text(GTK_ENTRY(entry), "h.l+o");
    CHECK(wait_for_results(panel), "regex search completed");
    if (tree != NULL) {
        GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(tree));
        CHECK(count_top_rows(model) == 2, "regex matches grouped into two files");
        CHECK(count_match_rows(model) == 2, "regex matched two lines");
    }

    gtk_entry_set_text(GTK_ENTRY(entry), "([");
    CHECK(wait_for_error(panel), "invalid regex is reported");

    gtk_widget_destroy(panel);
    g_object_unref(panel);
    g_unlink(f1);
    g_unlink(f2);
    g_unlink(link);
    g_rmdir(sub);
    g_rmdir(dir);
    g_free(dir);
}

int main(int argc, char **argv)
{
    if (!gtk_init_check(&argc, &argv)) return 77;
    test_search();
    if (failures == 0) g_print("project-search: all tests passed\n");
    return failures == 0 ? 0 : 1;
}

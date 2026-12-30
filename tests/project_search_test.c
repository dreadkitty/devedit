#define _POSIX_C_SOURCE 200809L

#include <gtk/gtk.h>
#include <unistd.h>
#include <sys/stat.h>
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

static void test_search_unreadable_directory(void)
{
    if (geteuid() == 0) return;
    g_autoptr(GError) error = NULL;
    gchar *dir = g_dir_make_tmp("devedit-ps-denied-XXXXXX", &error);
    CHECK(dir != NULL, "create unreadable-directory temp dir");
    if (dir == NULL) return;
    g_autofree gchar *denied = g_build_filename(dir, "denied", NULL);
    g_autofree gchar *file = g_build_filename(denied, "hidden.txt", NULL);
    CHECK(g_mkdir(denied, 0700) == 0, "create nested directory");
    CHECK(g_file_set_contents(file, "hiddenneedle\n", -1, &error),
          "write hidden match");
    CHECK(g_chmod(denied, 0000) == 0, "remove directory read permission");
    GDir *probe = g_dir_open(denied, 0, NULL);
    if (probe != NULL) {
        g_dir_close(probe);
        g_chmod(denied, 0700);
        g_unlink(file);
        g_rmdir(denied);
        g_rmdir(dir);
        g_free(dir);
        return;
    }

    GtkWidget *panel = devedit_project_search_new(NULL, NULL);
    g_object_ref_sink(panel);
    devedit_project_search_set_root(panel, dir);
    GtkWidget *entry = find_by_type(panel, GTK_TYPE_ENTRY);
    CHECK(entry != NULL, "find unreadable-directory search entry");
    gtk_entry_set_text(GTK_ENTRY(entry), "hiddenneedle");
    CHECK(wait_for_results(panel), "search with unreadable directory completed");
    GtkWidget *status = find_status(panel);
    CHECK(status != NULL &&
          strstr(gtk_label_get_text(GTK_LABEL(status)), "1 directory could not be scanned") != NULL,
          "search explains that an unreadable directory was omitted");
    gtk_widget_destroy(panel);
    g_object_unref(panel);

    g_chmod(denied, 0700);
    g_unlink(file);
    g_rmdir(denied);
    g_rmdir(dir);
    g_free(dir);
}

static void test_search_snapshot_symlink_parent(void)
{
    g_autoptr(GError) error = NULL;
    gchar *base = g_dir_make_tmp("devedit-ps-alias-XXXXXX", &error);
    CHECK(base != NULL, "create symlink-parent temp dir");
    if (base == NULL) return;
    g_autofree gchar *real_parent = g_build_filename(base, "real", NULL);
    g_autofree gchar *workspace = g_build_filename(real_parent, "workspace", NULL);
    g_autofree gchar *alias_parent = g_build_filename(base, "alias", NULL);
    g_autofree gchar *alias_root = g_build_filename(alias_parent, "workspace", NULL);
    g_autofree gchar *file = g_build_filename(workspace, "doc.txt", NULL);
    CHECK(g_mkdir_with_parents(workspace, 0700) == 0, "create real workspace");
    CHECK(symlink(real_parent, alias_parent) == 0, "create symlinked parent");
    CHECK(g_file_set_contents(file, "diskneedle\n", -1, &error),
          "write on-disk workspace file");

    GtkWidget *panel = devedit_project_search_new(NULL, NULL);
    g_object_ref_sink(panel);
    devedit_project_search_set_root(panel, alias_root);
    const DevEditProjectSearchSnapshot snapshots[] = {
        { file, "unsavedneedle\n" }
    };
    devedit_project_search_set_snapshots(panel, snapshots, G_N_ELEMENTS(snapshots));
    GtkWidget *entry = find_by_type(panel, GTK_TYPE_ENTRY);
    CHECK(entry != NULL, "find symlink-parent search entry");
    gtk_entry_set_text(GTK_ENTRY(entry), "unsavedneedle");
    CHECK(wait_for_results(panel), "search finds unsaved snapshot through symlinked parent");
    GtkWidget *status = find_status(panel);
    CHECK(status != NULL && strstr(gtk_label_get_text(GTK_LABEL(status)), "1 lines in 1 files") != NULL,
          "realpath-normalized snapshot matches the real workspace root");
    gtk_entry_set_text(GTK_ENTRY(entry), "diskneedle");
    CHECK(wait_for_results(panel), "disk content search completed");
    status = find_status(panel);
    CHECK(status != NULL && strstr(gtk_label_get_text(GTK_LABEL(status)), "No matches") != NULL,
          "unsaved snapshot replaces disk content for the open document");
    gtk_widget_destroy(panel);
    g_object_unref(panel);

    g_unlink(file);
    g_rmdir(workspace);
    g_unlink(alias_parent);
    g_rmdir(real_parent);
    g_rmdir(base);
    g_free(base);
}

static void test_search_scan_limit(void)
{
    g_autoptr(GError) error = NULL;
    gchar *dir = g_dir_make_tmp("devedit-ps-depth-XXXXXX", &error);
    CHECK(dir != NULL, "create deep-scan temp dir");
    if (dir == NULL) return;
    GPtrArray *dirs = g_ptr_array_new_with_free_func(g_free);
    gchar *current = g_strdup(dir);
    for (guint i = 0; i < 40; i++) {
        gchar *next = g_build_filename(current, "nested", NULL);
        CHECK(g_mkdir(next, 0700) == 0, "create nested directory");
        g_ptr_array_add(dirs, next);
        g_free(current);
        current = g_strdup(next);
    }
    g_autofree gchar *deep_file = g_build_filename(current, "deep.txt", NULL);
    CHECK(g_file_set_contents(deep_file, "deepneedle\\n", -1, &error),
          "write file beyond scan depth");
    g_free(current);

    GtkWidget *panel = devedit_project_search_new(NULL, NULL);
    g_object_ref_sink(panel);
    devedit_project_search_set_root(panel, dir);
    GtkWidget *entry = find_by_type(panel, GTK_TYPE_ENTRY);
    CHECK(entry != NULL, "find deep-scan search entry");
    gtk_entry_set_text(GTK_ENTRY(entry), "deepneedle");
    CHECK(wait_for_results(panel), "deep-scan search completed");
    GtkWidget *status = find_status(panel);
    CHECK(status != NULL &&
          strstr(gtk_label_get_text(GTK_LABEL(status)), "workspace scan limit reached") != NULL,
          "depth-limited search explains that the scan was incomplete");
    gtk_widget_destroy(panel);
    g_object_unref(panel);

    g_unlink(deep_file);
    for (guint i = dirs->len; i > 0; i--)
        g_rmdir(g_ptr_array_index(dirs, i - 1));
    g_ptr_array_unref(dirs);
    g_rmdir(dir);
    g_free(dir);
}

static void test_search_edges(void)
{
    g_autoptr(GError) error = NULL;
    gchar *dir = g_dir_make_tmp("devedit-ps-edges-XXXXXX", &error);
    CHECK(dir != NULL, "create temp dir");
    if (dir == NULL) return;
    g_autofree gchar *sub = g_build_filename(dir, "sub", NULL);
    g_autofree gchar *f1 = g_build_filename(dir, "a.txt", NULL);
    g_autofree gchar *f2 = g_build_filename(sub, "b.txt", NULL);
    g_autofree gchar *dirlink = g_build_filename(dir, "dir-link", NULL);
    g_autofree gchar *big = g_build_filename(dir, "big.bin", NULL);
    g_autofree gchar *many = g_build_filename(dir, "many.txt", NULL);
    g_autofree gchar *exact = g_build_filename(dir, "exact.txt", NULL);
    CHECK(g_mkdir_with_parents(sub, 0700) == 0, "create subdir");
    CHECK(g_file_set_contents(f1, "hello world\n", -1, &error), "write a.txt");
    CHECK(g_file_set_contents(f2, "hello again\n", -1, &error), "write b.txt");
    CHECK(symlink(sub, dirlink) == 0, "create directory symlink inside root");

    GString *big_content = g_string_new("hello big\n");
    g_autofree gchar *chunk = g_strnfill(8192, 'x');
    for (guint i = 0; i < 257; i++) g_string_append(big_content, chunk);
    CHECK(g_file_set_contents(big, big_content->str, (gssize)big_content->len, &error),
          "write oversized file");
    g_string_free(big_content, TRUE);

    GString *many_content = g_string_new(NULL);
    for (gint i = 0; i < 600; i++)
        g_string_append_printf(many_content, "needle %d\n", i);
    CHECK(g_file_set_contents(many, many_content->str, (gssize)many_content->len, &error),
          "write many-matches file");
    g_string_free(many_content, TRUE);

    GString *exact_content = g_string_new(NULL);
    for (gint i = 0; i < 500; i++)
        g_string_append_printf(exact_content, "exactneedle %d\n", i);
    CHECK(g_file_set_contents(exact, exact_content->str,
                              (gssize)exact_content->len, &error),
          "write exact-limit file");
    g_string_free(exact_content, TRUE);

    /* Caseless regex matches differently-cased text. */
    GtkWidget *panel = devedit_project_search_new(NULL, NULL);
    g_object_ref_sink(panel);
    devedit_project_search_set_root(panel, dir);
    GtkWidget *regex_btn = find_toggle_by_label(panel, ".*");
    CHECK(regex_btn != NULL, "find regex toggle");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(regex_btn), TRUE);
    GtkWidget *entry = find_by_type(panel, GTK_TYPE_ENTRY);
    gtk_entry_set_text(GTK_ENTRY(entry), "HELLO");
    CHECK(wait_for_results(panel), "caseless regex search completed");
    GtkWidget *tree = find_by_type(panel, GTK_TYPE_TREE_VIEW);
    if (tree != NULL) {
        GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(tree));
        CHECK(count_top_rows(model) == 2, "caseless regex grouped into two files");
        CHECK(count_match_rows(model) == 2, "caseless regex matched two lines");
    }
    gtk_widget_destroy(panel);
    g_object_unref(panel);

    /* Directory symlinks and oversized files are skipped during the scan. */
    panel = devedit_project_search_new(NULL, NULL);
    g_object_ref_sink(panel);
    devedit_project_search_set_root(panel, dir);
    entry = find_by_type(panel, GTK_TYPE_ENTRY);
    gtk_entry_set_text(GTK_ENTRY(entry), "hello");
    CHECK(wait_for_results(panel), "literal search completed");
    tree = find_by_type(panel, GTK_TYPE_TREE_VIEW);
    if (tree != NULL) {
        GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(tree));
        CHECK(count_top_rows(model) == 2, "symlink dir and oversized file skipped");
        CHECK(count_match_rows(model) == 2, "only real files matched");
    }
    GtkWidget *status = find_status(panel);
    CHECK(status != NULL && strstr(gtk_label_get_text(GTK_LABEL(status)), "1 file skipped") != NULL,
          "oversized files are reported as skipped");
    gtk_widget_destroy(panel);
    g_object_unref(panel);

    /* Exactly 500 matches should not claim that additional results were hidden. */
    panel = devedit_project_search_new(NULL, NULL);
    g_object_ref_sink(panel);
    devedit_project_search_set_root(panel, dir);
    entry = find_by_type(panel, GTK_TYPE_ENTRY);
    gtk_entry_set_text(GTK_ENTRY(entry), "exactneedle");
    CHECK(wait_for_results(panel), "exact-limit search completed");
    tree = find_by_type(panel, GTK_TYPE_TREE_VIEW);
    if (tree != NULL) {
        GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(tree));
        CHECK(count_match_rows(model) == 500, "exact-limit search returns 500 matches");
    }
    status = find_status(panel);
    CHECK(status != NULL &&
          strstr(gtk_label_get_text(GTK_LABEL(status)), "500-result display cap") != NULL,
          "exactly 500 matches describe the display cap without claiming hidden results");

    /* More than 500 results are capped and the status notes the limit. */
    gtk_entry_set_text(GTK_ENTRY(entry), "needle");
    CHECK(wait_for_results(panel), "capped search completed");
    tree = find_by_type(panel, GTK_TYPE_TREE_VIEW);
    if (tree != NULL) {
        GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(tree));
        CHECK(count_top_rows(model) == 1, "capped results in one file");
        CHECK(count_match_rows(model) == 500, "results capped at 500");
    }
    status = find_status(panel);
    CHECK(status != NULL &&
          strstr(gtk_label_get_text(GTK_LABEL(status)), "500-result display cap") != NULL,
          "over-limit results note the display cap");
    gtk_widget_destroy(panel);
    g_object_unref(panel);

    g_unlink(f1);
    g_unlink(f2);
    g_unlink(dirlink);
    g_unlink(big);
    g_unlink(many);
    g_unlink(exact);
    g_rmdir(sub);
    g_rmdir(dir);
    g_free(dir);
}

static void test_replace_text(void)
{
    g_autoptr(GError) error = NULL;
    guint count = 0;
    g_autofree gchar *out = NULL;

    g_clear_pointer(&out, g_free);
    out = devedit_project_replace_text("hello world hello", "hello", "hi",
                                       TRUE, FALSE, &count, &error);
    CHECK(out != NULL && g_strcmp0(out, "hi world hi") == 0, "plain replace all");
    CHECK(count == 2, "plain replace count");

    g_clear_pointer(&out, g_free);
    out = devedit_project_replace_text("Hello HELLO hello", "hello", "hi",
                                       FALSE, FALSE, &count, &error);
    CHECK(out != NULL && g_strcmp0(out, "hi hi hi") == 0, "caseless plain replace");
    CHECK(count == 3, "caseless replace count");

    g_clear_pointer(&out, g_free);
    out = devedit_project_replace_text("a.b axb", "a.b", "X",
                                       TRUE, FALSE, &count, &error);
    CHECK(out != NULL && g_strcmp0(out, "X axb") == 0, "plain query is literal");
    CHECK(count == 1, "literal query count");

    g_clear_pointer(&out, g_free);
    out = devedit_project_replace_text("path C:\\tmp", "C:\\tmp", "D:\\tmp",
                                       TRUE, FALSE, &count, &error);
    CHECK(out != NULL && g_strcmp0(out, "path D:\\tmp") == 0,
          "backslash replacement stays literal");

    g_clear_pointer(&out, g_free);
    out = devedit_project_replace_text("abc-123", "([a-z]+)-(\\d+)", "\\2-\\1",
                                       TRUE, TRUE, &count, &error);
    CHECK(out != NULL && g_strcmp0(out, "123-abc") == 0, "regex backreference");
    CHECK(count == 1, "regex replace count");

    g_clear_pointer(&out, g_free);
    out = devedit_project_replace_text("foo FOO", "foo", "x",
                                       FALSE, TRUE, &count, &error);
    CHECK(out != NULL && g_strcmp0(out, "x x") == 0, "caseless regex replace");

    g_clear_pointer(&out, g_free);
    out = devedit_project_replace_text("hello", "hello", "", TRUE, FALSE, &count, &error);
    CHECK(out != NULL && g_strcmp0(out, "") == 0 && count == 1,
          "replace with empty string");

    g_clear_pointer(&out, g_free);
    out = devedit_project_replace_text("hello", "zzz", "x", TRUE, FALSE, &count, &error);
    CHECK(out != NULL && g_strcmp0(out, "hello") == 0 && count == 0,
          "no match leaves text unchanged");

    g_clear_pointer(&out, g_free);
    out = devedit_project_replace_text("hello", "([", "x", TRUE, TRUE, &count, &error);
    CHECK(out == NULL && error != NULL, "invalid regex reports error");
    g_clear_error(&error);
}

static void test_replace_file(void)
{
    g_autoptr(GError) error = NULL;
    gchar *dir = g_dir_make_tmp("devedit-pr-test-XXXXXX", &error);
    CHECK(dir != NULL, "create temp dir");
    if (dir == NULL) return;
    g_autofree gchar *f1 = g_build_filename(dir, "a.txt", NULL);
    g_autofree gchar *f2 = g_build_filename(dir, "b.txt", NULL);
    CHECK(g_file_set_contents(f1, "hello world\nhello again\n", -1, &error), "write a.txt");
    CHECK(g_file_set_contents(f2, "nothing here\n", -1, &error), "write b.txt");
    CHECK(g_chmod(f1, 0750) == 0, "chmod a.txt");
    struct stat before = {0};
    CHECK(g_stat(f1, &before) == 0, "stat original ownership");

    guint count = 0;
    gboolean skipped = FALSE;
    g_autofree gchar *contents = NULL;

    CHECK(devedit_project_replace_file(f1, "hello", "hi", TRUE, FALSE,
                                       &count, &skipped, &error),
          "matching file rewritten");
    CHECK(count == 2 && !skipped, "replace count and not skipped");
    CHECK(g_file_get_contents(f1, &contents, NULL, &error), "read replaced file");
    CHECK(g_strcmp0(contents, "hi world\nhi again\n") == 0, "file content replaced");
    g_clear_pointer(&contents, g_free);
    struct stat st;
    CHECK(g_stat(f1, &st) == 0 && (st.st_mode & 0777) == 0750, "permission bits preserved");
    CHECK(st.st_uid == before.st_uid && st.st_gid == before.st_gid,
          "owner and group are preserved");

    CHECK(!devedit_project_replace_file(f2, "hello", "hi", TRUE, FALSE,
                                        &count, &skipped, &error),
          "no-match file not rewritten");
    CHECK(count == 0 && !skipped, "no-match count zero");
    CHECK(g_file_get_contents(f2, &contents, NULL, &error), "read b.txt");
    CHECK(g_strcmp0(contents, "nothing here\n") == 0, "no-match file unchanged");
    g_clear_pointer(&contents, g_free);

    CHECK(!devedit_project_replace_file(f1, "([", "x", TRUE, TRUE,
                                        &count, &skipped, &error),
          "invalid regex fails");
    CHECK(error != NULL, "invalid regex error set");
    g_clear_error(&error);

    CHECK(g_file_set_contents(f2, "Hello HELLO\n", -1, &error), "rewrite b.txt");
    CHECK(devedit_project_replace_file(f2, "hello", "hi", FALSE, FALSE,
                                       &count, &skipped, &error),
          "caseless file replace");
    CHECK(count == 2, "caseless file count");
    CHECK(g_file_get_contents(f2, &contents, NULL, &error), "read b.txt again");
    CHECK(g_strcmp0(contents, "hi hi\n") == 0, "caseless file content replaced");

    g_autofree gchar *fifo = g_build_filename(dir, "pipe", NULL);
    CHECK(mkfifo(fifo, 0600) == 0, "create FIFO fixture");
    CHECK(!devedit_project_replace_file(fifo, "hello", "hi", TRUE, FALSE,
                                        &count, &skipped, &error),
          "FIFO is never rewritten as a regular file");
    CHECK(skipped, "FIFO target is reported as skipped");
    g_clear_error(&error);
    g_unlink(fifo);

    g_unlink(f1);
    g_unlink(f2);
    g_rmdir(dir);
    g_free(dir);
}

int main(int argc, char **argv)
{
    if (!gtk_init_check(&argc, &argv)) return 77;
    test_search();
    test_search_edges();
    test_search_unreadable_directory();
    test_search_snapshot_symlink_parent();
    test_replace_text();
    test_replace_file();
    test_search_scan_limit();
    if (failures == 0) g_print("project-search: all tests passed\n");
    return failures == 0 ? 0 : 1;
}

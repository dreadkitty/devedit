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

int main(int argc, char **argv)
{
    if (!gtk_init_check(&argc, &argv)) return 77;
    test_workspace_root_policy();
    if (failures == 0) g_print("workspace: all tests passed\n");
    return failures == 0 ? 0 : 1;
}

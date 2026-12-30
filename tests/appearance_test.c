#include <gtk/gtk.h>

#include <string.h>

#include "appearance.h"

static gint failures = 0;

#define CHECK(cond, msg) G_STMT_START { \
    if (!(cond)) { g_printerr("  [FAIL] %s\n", msg); failures++; } \
} G_STMT_END

static void test_append_css(void)
{
    DevEditAppearancePalette p = {
        "#111111", "#222222", "#333333", "#444444",
        "#555555", "#666666", "#777777", "#888888"
    };
    GString *css = g_string_new(NULL);
    devedit_appearance_append_css(css, &p);

    CHECK(strstr(css->str, ".devedit-explorer") != NULL, "explorer rules present");
    CHECK(strstr(css->str, ".devedit-explorer button:checked") != NULL,
          "explorer toggle active state is styled");
    CHECK(strstr(css->str, ".devedit-explorer .explorer-header") != NULL,
          "explorer header hierarchy is styled");
    CHECK(strstr(css->str, ".devedit-explorer treeview.view cell") != NULL,
          "explorer rows have comfortable spacing");
    CHECK(strstr(css->str, ".devedit-explorer treeview.view row:selected") != NULL,
          "explorer selection state is styled");
    CHECK(strstr(css->str, ".devedit-activity") != NULL, "activity rules present");
    CHECK(strstr(css->str, ".devedit-tabs") != NULL, "tabs rules present");
    CHECK(strstr(css->str, ".devedit-status") != NULL, "status rules present");
    CHECK(strstr(css->str, ".devedit-status .devedit-status-control:hover") != NULL,
          "interactive status controls have hover feedback");
    CHECK(strstr(css->str, ".devedit-activity button:focus") != NULL,
          "activity controls have visible keyboard focus");
    CHECK(strstr(css->str, ".devedit-tabs tab:focus") != NULL,
          "editor tabs have visible keyboard focus");
    CHECK(strstr(css->str, ".devedit-breadcrumb") != NULL, "breadcrumb rules present");
    CHECK(strstr(css->str, "#111111") != NULL, "background color applied");
    CHECK(strstr(css->str, "#222222") != NULL, "surface color applied");
    CHECK(strstr(css->str, "#333333") != NULL, "overlay color applied");
    CHECK(strstr(css->str, "#444444") != NULL, "border color applied");
    CHECK(strstr(css->str, "#555555") != NULL, "hover color applied");
    CHECK(strstr(css->str, "#666666") != NULL, "text color applied");
    CHECK(strstr(css->str, "#777777") != NULL, "muted color applied");
    CHECK(strstr(css->str, "#888888") != NULL, "accent color applied");
    g_string_free(css, TRUE);
}

static void test_add_class(void)
{
    GtkWidget *label = gtk_label_new("test");
    devedit_appearance_add_class(label, "devedit-test-class");
    CHECK(gtk_style_context_has_class(gtk_widget_get_style_context(label),
                                      "devedit-test-class"),
          "class added to widget style context");
    gtk_widget_destroy(label);
}

int main(int argc, char **argv)
{
    if (!gtk_init_check(&argc, &argv)) return 77;
    test_append_css();
    test_add_class();
    if (failures == 0) g_print("appearance: all tests passed\n");
    return failures == 0 ? 0 : 1;
}

#include <gtk/gtk.h>

#include "themes.h"

static int failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        failures++; \
    } \
} while (0)

static gboolean rgba_equal(const GdkRGBA *a, const GdkRGBA *b)
{
    return ABS(a->red - b->red) < 0.01 && ABS(a->green - b->green) < 0.01 &&
           ABS(a->blue - b->blue) < 0.01;
}

int main(int argc, char **argv)
{
    if (!gtk_init_check(&argc, &argv)) {
        printf("css: skipped (no display)\n");
        return 77;
    }

    for (int i = 0; i < DEV_N_THEMES; i++) {
        const DevThemeDef *t = &dev_themes[i];
        g_autofree gchar *css = dev_theme_css(t, 11);
        g_autoptr(GError) e = NULL;
        GtkCssProvider *provider = gtk_css_provider_new();

        /* Every theme's stylesheet must parse in GTK — an invalid
         * property anywhere rejects the whole sheet. */
        if (!gtk_css_provider_load_from_data(provider, css, -1, &e)) {
            fprintf(stderr, "FAIL: %s CSS does not parse: %s\n",
                    t->name, e->message);
            failures++;
            g_object_unref(provider);
            continue;
        }

        /* The sidebar must actually compute the theme's surface color. */
        gtk_style_context_add_provider_for_screen(gdk_screen_get_default(),
            GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
        GtkWidget *win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
        GtkWidget *sidebar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_style_context_add_class(gtk_widget_get_style_context(sidebar),
                                    "devedit-explorer");
        gtk_container_add(GTK_CONTAINER(win), sidebar);
        GdkRGBA bg, expected;
        gtk_style_context_get_background_color(
            gtk_widget_get_style_context(sidebar), GTK_STATE_FLAG_NORMAL, &bg);
        gdk_rgba_parse(&expected, t->surface);
        CHECK(rgba_equal(&bg, &expected));
        if (!rgba_equal(&bg, &expected))
            fprintf(stderr, "FAIL: %s sidebar background does not match "
                    "theme surface\n", t->name);
        gtk_widget_destroy(win);
        gtk_style_context_remove_provider_for_screen(gdk_screen_get_default(),
            GTK_STYLE_PROVIDER(provider));
        g_object_unref(provider);
    }

    if (failures == 0) {
        printf("css: all tests passed\n");
        return 0;
    }
    fprintf(stderr, "css: %d failures\n", failures);
    return 1;
}

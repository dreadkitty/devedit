#include "themes.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        failures++; \
    } \
} while (0)

static gboolean is_hex_color(const char *c)
{
    if (c == NULL || c[0] != '#' || strlen(c) != 7) return FALSE;
    for (int i = 1; i < 7; i++)
        if (!((c[i] >= '0' && c[i] <= '9') ||
              (c[i] >= 'a' && c[i] <= 'f') ||
              (c[i] >= 'A' && c[i] <= 'F')))
            return FALSE;
    return TRUE;
}

int main(void)
{
    /* Every theme has complete, valid data. */
    for (int i = 0; i < DEV_N_THEMES; i++) {
        const DevThemeDef *t = &dev_themes[i];
        CHECK(t->name != NULL && t->name[0] != 0);
        CHECK(t->scheme != NULL && t->scheme[0] != 0);
        CHECK(t->dark);
        const char *colors[] = {
            t->bg, t->surface, t->overlay, t->border, t->hover,
            t->text, t->muted, t->accent, t->accent2,
            t->ok, t->warn, t->danger, t->info
        };
        for (gsize j = 0; j < sizeof(colors) / sizeof(colors[0]); j++)
            CHECK(is_hex_color(colors[j]));
    }

    /* Theme names are unique. */
    for (int i = 0; i < DEV_N_THEMES; i++)
        for (int j = i + 1; j < DEV_N_THEMES; j++)
            CHECK(strcmp(dev_themes[i].name, dev_themes[j].name) != 0);

    /* CSS generation contains the theme colors and requested font size. */
    for (int i = 0; i < DEV_N_THEMES; i++) {
        g_autofree gchar *css = dev_theme_css(&dev_themes[i], 11);
        CHECK(css != NULL && css[0] != 0);
        CHECK(strstr(css, "font-size: 11pt") != NULL);
        CHECK(strstr(css, dev_themes[i].bg) != NULL);
        CHECK(strstr(css, dev_themes[i].accent) != NULL);
        CHECK(strstr(css, "textview") != NULL);
    }

    /* Font size is honored. */
    g_autofree gchar *css16 = dev_theme_css(&dev_themes[0], 16);
    CHECK(strstr(css16, "font-size: 16pt") != NULL);

    /* Different themes produce different CSS. */
    g_autofree gchar *css_a = dev_theme_css(&dev_themes[0], 11);
    g_autofree gchar *css_b = dev_theme_css(&dev_themes[1], 11);
    CHECK(strcmp(css_a, css_b) != 0);

    if (failures == 0) {
        printf("themes: all tests passed\n");
        return 0;
    }
    fprintf(stderr, "themes: %d failures\n", failures);
    return 1;
}

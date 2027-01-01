#ifndef DEVEDIT_THEMES_H
#define DEVEDIT_THEMES_H

#include <glib.h>

typedef struct {
    const char *name, *scheme;
    gboolean dark;
    const char *bg, *surface, *overlay, *border, *hover;
    const char *text, *muted;
    const char *accent, *accent2;
    const char *ok, *warn, *danger, *info;
} DevThemeDef;

#define DEV_N_THEMES 6

extern const DevThemeDef dev_themes[DEV_N_THEMES];

/* Generate the GTK CSS for a theme at the given font size in points.
 * Returned string is owned by the caller. */
gchar *dev_theme_css(const DevThemeDef *t, gint font_size);

#endif

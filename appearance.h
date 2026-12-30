#ifndef DEVEDIT_APPEARANCE_H
#define DEVEDIT_APPEARANCE_H

#include <gtk/gtk.h>

/* Colors are CSS color values supplied by the current theme. */
typedef struct {
    const char *bg;
    const char *surface;
    const char *overlay;
    const char *border;
    const char *hover;
    const char *text;
    const char *muted;
    const char *accent;
} DevEditAppearancePalette;

/* Append application chrome rules to the theme's existing CSS. */
void devedit_appearance_append_css(GString *css,
                                  const DevEditAppearancePalette *palette);

/* Add a CSS class to a widget's style context. */
void devedit_appearance_add_class(GtkWidget *widget, const char *class_name);

#endif

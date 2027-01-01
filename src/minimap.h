#ifndef DEVEDIT_MINIMAP_H
#define DEVEDIT_MINIMAP_H

#include <gtk/gtk.h>

G_BEGIN_DECLS

/* Pure layout helpers, exposed for unit testing. */
guint minimap_line_step(guint n_lines, guint max_rows);
guint minimap_bar_width(guint line_len, guint max_len, guint max_width);
/* Returns the sampled line width, or zero when the sampled text is blank. */
guint minimap_line_length(GtkTextIter *line);

/* Creates a minimap strip tracking the given text view. The view is held
 * by weak pointer, so the strip is safe even if the view is destroyed
 * first (e.g. while a tab is being detached). */
GtkWidget *devedit_minimap_new(GtkTextView *view);

/* Sets the colors used when painting. All strings are #rrggbb colors. */
void devedit_minimap_set_palette(GtkWidget *minimap, const char *bg,
                                 const char *bar, const char *current,
                                 const char *viewport);

/* Paints the minimap into cr. Exposed so tests can render offscreen. */
void devedit_minimap_draw(cairo_t *cr, GtkTextView *view, guint width,
                          guint height, const char *bg, const char *bar,
                          const char *current, const char *viewport);

G_END_DECLS

#endif

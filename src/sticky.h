#ifndef DEVEDIT_STICKY_H
#define DEVEDIT_STICKY_H

#include <gtk/gtk.h>

G_BEGIN_DECLS

/* Sticky scroll context detection.
 * Finds the nearest previous line whose indentation is smaller than the
 * reference line's indentation — the heuristic "enclosing scope header"
 * (function, class, block) used to pin a context line at the top of the
 * viewport. Pure buffer logic, unit-testable without a display.
 * Returns the header line index, or -1 when there is none. */
gint sticky_header_line(GtkTextBuffer *buffer, gint line, guint tab_width,
                        guint max_lookback);

G_END_DECLS

#endif

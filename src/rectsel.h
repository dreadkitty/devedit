#ifndef DEVEDIT_RECTSEL_H
#define DEVEDIT_RECTSEL_H

#include <gtk/gtk.h>

G_BEGIN_DECLS

/* A position inside a text buffer: line index and character column. */
typedef struct {
    gint line;
    guint col;
} RectPos;

/* Normalizes two corners of a rectangular selection into top/bottom
 * line order and left/right column order. */
void rect_normalize(RectPos a, RectPos b, gint *top, gint *bottom,
                    guint *left, guint *right);

/* Number of characters on a line, excluding the line delimiter. */
guint rect_line_length(GtkTextBuffer *buffer, gint line);

/* Extracts the rectangular block as text: one line per buffer line,
 * joined with '\\n'. Columns past the end of a short line yield an
 * empty (or shortened) segment for that line. */
gchar *rect_extract(GtkTextBuffer *buffer, gint top, gint bottom,
                    guint left, guint right);

/* Replaces the rectangular block with the given text, interpreted as
 * one line per buffer line joined with '\\n'. Target lines beyond the
 * text keep their span deleted; extra text lines are inserted after
 * the block. Returns TRUE on success. */
gboolean rect_replace(GtkTextBuffer *buffer, gint top, gint bottom,
                      guint left, guint right, const gchar *text);

G_END_DECLS

#endif

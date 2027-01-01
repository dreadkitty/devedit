#ifndef DEVEDIT_MULTICUR_H
#define DEVEDIT_MULTICUR_H

#include <gtk/gtk.h>

G_BEGIN_DECLS

/* Multi-cursor editing model.
 * Every cursor is a GtkTextMark with right gravity, so positions track
 * inserts and deletes automatically (verified against GTK behavior).
 * The primary cursor remains the view's own insert mark; this model
 * mirrors input to the extra cursors only. Pure buffer operations, so
 * they are unit-testable without a display. */

typedef struct MultiCur MultiCur;

typedef enum {
    MC_LEFT,
    MC_RIGHT,
    MC_UP,
    MC_DOWN
} MultiCurMove;

MultiCur *multicur_new(GtkTextBuffer *buffer);
void multicur_free(MultiCur *mc);

guint multicur_count(const MultiCur *mc);
GtkTextMark *multicur_mark_at(MultiCur *mc, guint i);

/* Adds a cursor at (line, col), or removes the nearby one when a
 * cursor already sits within one column of the position. The primary
 * insertion position is never added as an extra cursor. */
void multicur_toggle_at(MultiCur *mc, gint line, guint col);
gboolean multicur_remove_at(MultiCur *mc, gint line, guint col);
void multicur_clear(MultiCur *mc);

/* Mirrors editing input to every extra cursor. Text is inserted at
 * each cursor; backspace/delete remove one character (joining lines at
 * edges like normal editing); move shifts every cursor. */
gboolean multicur_insert_text(MultiCur *mc, const gchar *text);
gboolean multicur_backspace(MultiCur *mc);
gboolean multicur_delete_forward(MultiCur *mc);
gboolean multicur_move(MultiCur *mc, MultiCurMove dir);

G_END_DECLS

#endif

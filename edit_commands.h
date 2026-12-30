#ifndef DEVEDIT_EDIT_COMMANDS_H
#define DEVEDIT_EDIT_COMMANDS_H

#include <gtk/gtk.h>

/* Move the cursor line or selected lines. Direction must be -1 or +1. */
gboolean dev_edit_move_lines(GtkTextBuffer *buffer, gint direction);

/* Delete the cursor line or the selected lines, including an empty last line. */
gboolean dev_edit_delete_lines(GtkTextBuffer *buffer);

/* Connect to a text view's key-press-event. Returns TRUE if the key was handled. */
gboolean dev_edit_handle_pair_key(GtkTextView *view, GdkEventKey *event);

#endif

#ifndef DEVEDIT_EDIT_COMMANDS_H
#define DEVEDIT_EDIT_COMMANDS_H

#include <gtk/gtk.h>

/* Move the cursor line or selected lines. Direction must be -1 or +1. */
gboolean dev_edit_move_lines(GtkTextBuffer *buffer, gint direction);

/* Delete the cursor line or the selected lines, including an empty last line. */
gboolean dev_edit_delete_lines(GtkTextBuffer *buffer);

/* Connect to a text view's key-press-event. Returns TRUE if the key was handled. */
gboolean dev_edit_handle_pair_key(GtkTextView *view, GdkEventKey *event);

/* Delete from the cursor to the end of the line. If the cursor is already
 * at the end of the line, deletes the line break instead, joining with the
 * next line. Returns FALSE when there is nothing to delete. */
gboolean dev_edit_kill_line(GtkTextBuffer *buffer);

/* Join the selected lines into one line separated by single spaces. With no
 * selection, joins the current line with the next one. Leading indentation
 * of the first line is preserved. Returns FALSE when there is nothing to
 * join. */
gboolean dev_edit_join_lines(GtkTextBuffer *buffer);

/* Remove trailing spaces and tabs from the selected lines, or from the whole
 * document when there is no selection. Returns TRUE when anything changed. */
gboolean dev_edit_trim_trailing(GtkTextBuffer *buffer);

#endif

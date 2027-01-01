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

typedef enum {
    DEV_EDIT_CASE_UPPER,
    DEV_EDIT_CASE_LOWER,
    DEV_EDIT_CASE_TITLE
} DevEditCaseMode;

/* Convert the case of the selection, or of the word at the cursor when there
 * is no selection. Title mode capitalizes the first letter of each word and
 * lowercases the rest. Returns FALSE when there is nothing to convert. */
gboolean dev_edit_change_case(GtkTextBuffer *buffer, DevEditCaseMode mode);

/* Sort the selected lines, or the whole document when there is no selection,
 * in natural string order. Returns FALSE when there is nothing to sort. */
gboolean dev_edit_sort_lines(GtkTextBuffer *buffer);

/* Delete from the start of the line to the cursor. If the cursor is already
 * at the start of the line, deletes the previous line break instead.
 * Returns FALSE when there is nothing to delete. */
gboolean dev_edit_kill_line_backward(GtkTextBuffer *buffer);

/* Find the bracket matching the bracket at (or just before) the cursor and
 * store its position in match. Strings and comments are skipped. Returns
 * FALSE when no match exists. */
gboolean dev_edit_find_matching_bracket(GtkTextBuffer *buffer, GtkTextIter *match);

/* Delete from the cursor to the end of the current word. When the cursor is
 * not inside a word, deletes following whitespace and then the next word.
 * Deletes the current selection when there is one. Returns FALSE when there
 * is nothing to delete. */
gboolean dev_edit_delete_word_forward(GtkTextBuffer *buffer);

/* Delete from the start of the current or previous word to the cursor. When
 * the cursor is not right after a word, deletes preceding whitespace and
 * then the previous word. Deletes the current selection when there is one.
 * Returns FALSE when there is nothing to delete. */
gboolean dev_edit_delete_word_backward(GtkTextBuffer *buffer);

/* Move the cursor (insert mark) by one word. Forward moves to the end of the
 * current word, or past following non-word characters to the end of the next
 * word. Backward is the mirror image, stopping at word starts. Words are runs
 * of alphanumeric, underscore, or Unicode combining mark characters. */
void dev_edit_move_word(GtkTextBuffer *buffer, gint direction);

#endif

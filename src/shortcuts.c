#include "shortcuts.h"

void dev_show_shortcuts(GtkWindow *parent)
{
    static const char *const rows[][2] = {
        { "Ctrl+N", "New file" },
        { "Ctrl+O", "Open file" },
        { "Ctrl+P", "Quick open file" },
        { "Ctrl+B", "Toggle sidebar" },
        { "Ctrl+Shift+drag", "Rectangular selection (Ctrl+C/V block-wise)" },
        { "Ctrl+click", "Add/remove cursor (multi-cursor)" },
        { "Ctrl+Shift+E", "Focus Explorer" },
        { "Ctrl+Shift+F", "Search workspace" },
        { "Ctrl+\\", "Toggle split view" },
        { "Ctrl+S", "Save" },
        { "Ctrl+Shift+S", "Save as" },
        { "Ctrl+Alt+S", "Save all" },
        { "Ctrl+Shift+T", "Reopen closed tab" },
        { "Ctrl+W", "Close tab" },
        { "Ctrl+Q", "Quit" },
        { "Ctrl+Z / Ctrl+Y", "Undo / Redo" },
        { "Ctrl+A", "Select all" },
        { "Ctrl+F", "Find" },
        { "Ctrl+H", "Find and replace" },
        { "F3 / Shift+F3", "Find next / previous" },
        { "Ctrl+F2", "Highlight word at cursor" },
        { "Ctrl+G", "Go to line" },
        { "Ctrl+D", "Duplicate line" },
        { "Ctrl+Shift+K", "Delete line" },
        { "Ctrl+K", "Kill line to end" },
        { "Ctrl+J", "Join lines" },
        { "Ctrl+Space", "Word completion" },
        { "Ctrl+Delete / Ctrl+Backspace", "Delete word forward / backward" },
        { "Ctrl+Left / Ctrl+Right", "Move by word" },
        { "Ctrl+Enter / Ctrl+Shift+Enter", "Insert line below / above" },
        { "Alt+Up / Alt+Down", "Move line" },
        { "Ctrl+/", "Toggle comment" },
        { "Ctrl+Shift+M", "Toggle minimap" },
        { "Ctrl+Shift+P", "Command palette" },
        { "Ctrl+Alt+T", "Cycle theme" },
        { "Ctrl+Tab / Ctrl+Shift+Tab", "Next / previous tab" },
        { "Ctrl+PageUp / Ctrl+PageDown", "Previous / next tab" },
        { "Ctrl++ / Ctrl+- / Ctrl+0", "Zoom in / out / reset" },
        { "Ctrl+Scroll", "Zoom in / out" },
        { "F2", "Toggle bookmark" },
        { "F5", "Reload from disk" },
        { "F11", "Toggle fullscreen" },
        { "F1", "This help" },
    };
    GtkWidget *dlg = gtk_dialog_new_with_buttons("Keyboard Shortcuts",
        parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "_Close", GTK_RESPONSE_CLOSE, NULL);
    gtk_window_set_default_size(GTK_WINDOW(dlg), 440, 560);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 18);
    gtk_widget_set_margin_start(grid, 16);
    gtk_widget_set_margin_end(grid, 16);
    gtk_widget_set_margin_top(grid, 16);
    gtk_widget_set_margin_bottom(grid, 16);
    for (gsize i = 0; i < G_N_ELEMENTS(rows); i++) {
        GtkWidget *k = gtk_label_new(rows[i][0]);
        gtk_style_context_add_class(gtk_widget_get_style_context(k), "accel");
        gtk_label_set_xalign(GTK_LABEL(k), 0.0);
        GtkWidget *v = gtk_label_new(rows[i][1]);
        gtk_label_set_xalign(GTK_LABEL(v), 0.0);
        gtk_grid_attach(GTK_GRID(grid), k, 0, (gint)i, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), v, 1, (gint)i, 1, 1);
    }
    GtkWidget *scroller = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(scroller), grid);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dlg))),
                       scroller, TRUE, TRUE, 0);
    gtk_widget_show_all(dlg);
    gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
}

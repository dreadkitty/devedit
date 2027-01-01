#include "palette.h"

#include "fuzzy.h"

/* Palette as a modal dialog driven by gtk_dialog_run. This cannot wedge
 * the way a popover can. The command table is owned by the caller and
 * must outlive the dialog. */
static GtkWidget *palette_dialog = NULL;
static GtkWidget *palette_list = NULL;
static GtkWidget *palette_entry = NULL;
static const DevPaletteCmd *palette_chosen = NULL;
static gboolean palette_open_flag = FALSE;
static const DevPaletteCmd *palette_cmds = NULL;
static gsize palette_n_cmds = 0;

static void palette_destroyed(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    palette_dialog = NULL;
    palette_list = NULL;
    palette_entry = NULL;
}

static void palette_execute(GtkWidget *dlg, const DevPaletteCmd *cmd)
{
    palette_chosen = cmd;
    gtk_dialog_response(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT);
}

static void palette_row_activated(GtkListBox *box, GtkListBoxRow *row, gpointer data)
{
    (void)box;
    if (row == NULL) return;
    palette_execute(GTK_WIDGET(data), g_object_get_data(G_OBJECT(row), "palette-cmd"));
}

static void palette_move_selection(gint dir)
{
    GList *children = gtk_container_get_children(GTK_CONTAINER(palette_list));
    gint total = (gint)g_list_length(children);
    g_list_free(children);
    GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(palette_list));
    gint idx = row ? gtk_list_box_row_get_index(row) : (dir > 0 ? -1 : 0);
    gint i = idx + dir;
    while (i >= 0 && i < total) {
        GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(palette_list), i);
        if (r != NULL && gtk_widget_get_visible(GTK_WIDGET(r))) {
            gtk_list_box_select_row(GTK_LIST_BOX(palette_list), r);
            return;
        }
        i += dir;
    }
}

static gboolean palette_key_cb(GtkWidget *w, GdkEventKey *ev, gpointer data)
{
    GtkWidget *dlg = GTK_WIDGET(data);
    (void)w;
    switch (ev->keyval) {
    case GDK_KEY_Escape:
        gtk_dialog_response(GTK_DIALOG(dlg), GTK_RESPONSE_CANCEL);
        return TRUE;
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter: {
        /* Never run a row the current filter has hidden. */
        GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(palette_list));
        if (row != NULL && !gtk_widget_get_visible(GTK_WIDGET(row))) row = NULL;
        if (row == NULL)
            for (gint i = 0; row == NULL; i++) {
                GtkListBoxRow *candidate =
                    gtk_list_box_get_row_at_index(GTK_LIST_BOX(palette_list), i);
                if (candidate == NULL) break;
                if (gtk_widget_get_visible(GTK_WIDGET(candidate))) row = candidate;
            }
        if (row != NULL)
            palette_execute(dlg, g_object_get_data(G_OBJECT(row), "palette-cmd"));
        return TRUE;
    }
    case GDK_KEY_Down:
        palette_move_selection(+1);
        return TRUE;
    case GDK_KEY_Up:
        palette_move_selection(-1);
        return TRUE;
    default:
        return FALSE;
    }
}

typedef struct { gint score; gsize idx; const DevPaletteCmd *cmd; } PaletteMatch;

static gint palette_match_cmp(gconstpointer a, gconstpointer b)
{
    const PaletteMatch *ma = a, *mb = b;
    if (ma->score != mb->score)
        return (ma->score < mb->score) - (ma->score > mb->score); /* descending */
    return (ma->idx > mb->idx) - (ma->idx < mb->idx); /* stable: original order */
}

static GtkWidget *palette_build_row(const DevPaletteCmd *cmd)
{
    GtkWidget *row = gtk_list_box_row_new();
    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_margin_start(hbox, 8);
    gtk_widget_set_margin_end(hbox, 8);
    gtk_widget_set_margin_top(hbox, 4);
    gtk_widget_set_margin_bottom(hbox, 4);
    GtkWidget *cat = gtk_label_new(cmd->category);
    gtk_style_context_add_class(gtk_widget_get_style_context(cat), "accel");
    gtk_label_set_xalign(GTK_LABEL(cat), 0.0);
    gtk_widget_set_size_request(cat, 56, -1);
    GtkWidget *lbl = gtk_label_new(cmd->label);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0);
    gtk_box_pack_start(GTK_BOX(hbox), cat, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hbox), lbl, TRUE, TRUE, 0);
    if (cmd->accel[0] != 0) {
        GtkWidget *acc = gtk_label_new(cmd->accel);
        gtk_style_context_add_class(gtk_widget_get_style_context(acc), "accel");
        gtk_box_pack_end(GTK_BOX(hbox), acc, FALSE, FALSE, 0);
    }
    gtk_container_add(GTK_CONTAINER(row), hbox);
    g_object_set_data(G_OBJECT(row), "palette-cmd", (gpointer)cmd);
    return row;
}

static void palette_filter_cb(GtkEditable *e, gpointer data)
{
    (void)data;
    const char *q = gtk_entry_get_text(GTK_ENTRY(e));
    GList *children = gtk_container_get_children(GTK_CONTAINER(palette_list));
    for (GList *l = children; l != NULL; l = l->next)
        gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(children);

    GArray *matches = g_array_new(FALSE, FALSE, sizeof(PaletteMatch));
    for (gsize i = 0; i < palette_n_cmds; i++) {
        const DevPaletteCmd *cmd = &palette_cmds[i];
        gint score = dev_fuzzy_score(cmd->label, q);
        gint cat = dev_fuzzy_score(cmd->category, q);
        if (cat > score) score = cat;
        if (score < 0) continue;
        PaletteMatch m = { score, i, cmd };
        g_array_append_val(matches, m);
    }
    g_array_sort(matches, palette_match_cmp);

    for (guint i = 0; i < matches->len; i++) {
        GtkWidget *row =
            palette_build_row(g_array_index(matches, PaletteMatch, i).cmd);
        gtk_container_add(GTK_CONTAINER(palette_list), row);
        gtk_widget_show_all(row);
        if (i == 0)
            gtk_list_box_select_row(GTK_LIST_BOX(palette_list),
                                    GTK_LIST_BOX_ROW(row));
    }
    g_array_unref(matches);
}

void dev_palette_run(GtkWindow *parent, const DevPaletteCmd *cmds,
                     gsize n_cmds)
{
    if (palette_open_flag) return;
    palette_open_flag = TRUE;
    palette_cmds = cmds;
    palette_n_cmds = n_cmds;

    if (palette_dialog == NULL) {
        palette_dialog = gtk_dialog_new();
        gtk_window_set_modal(GTK_WINDOW(palette_dialog), TRUE);
        gtk_window_set_destroy_with_parent(GTK_WINDOW(palette_dialog), TRUE);
        gtk_window_set_title(GTK_WINDOW(palette_dialog), "Command Palette");
        gtk_window_set_default_size(GTK_WINDOW(palette_dialog), 460, 420);
        gtk_style_context_add_class(gtk_widget_get_style_context(palette_dialog),
                                    "devedit-palette");
        g_signal_connect(palette_dialog, "destroy", G_CALLBACK(palette_destroyed), NULL);

        GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(palette_dialog));
        gtk_container_set_border_width(GTK_CONTAINER(content), 0);
        gtk_box_set_spacing(GTK_BOX(content), 0);

        palette_entry = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(palette_entry), "Type a command...");
        atk_object_set_name(gtk_widget_get_accessible(palette_entry), "Search commands");
        gtk_widget_set_margin_start(palette_entry, 8);
        gtk_widget_set_margin_end(palette_entry, 8);
        gtk_widget_set_margin_top(palette_entry, 8);
        gtk_box_pack_start(GTK_BOX(content), palette_entry, FALSE, FALSE, 0);

        GtkWidget *scroller = gtk_scrolled_window_new(NULL, NULL);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller),
                                       GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        palette_list = gtk_list_box_new();
        gtk_list_box_set_selection_mode(GTK_LIST_BOX(palette_list), GTK_SELECTION_BROWSE);
        gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(palette_list), TRUE);
        g_signal_connect(palette_list, "row-activated",
                         G_CALLBACK(palette_row_activated), palette_dialog);
        gtk_container_add(GTK_CONTAINER(scroller), palette_list);
        gtk_box_pack_start(GTK_BOX(content), scroller, TRUE, TRUE, 0);

        g_signal_connect(palette_entry, "changed", G_CALLBACK(palette_filter_cb), NULL);
        g_signal_connect(palette_entry, "key-press-event", G_CALLBACK(palette_key_cb),
                         palette_dialog);
        gtk_widget_show_all(content);
    }
    gtk_window_set_transient_for(GTK_WINDOW(palette_dialog), parent);

    palette_chosen = NULL;
    gtk_entry_set_text(GTK_ENTRY(palette_entry), "");
    palette_filter_cb(GTK_EDITABLE(palette_entry), NULL);
    gtk_window_set_focus(GTK_WINDOW(palette_dialog), palette_entry);
    gint resp = gtk_dialog_run(GTK_DIALOG(palette_dialog));
    gtk_widget_hide(palette_dialog);
    palette_open_flag = FALSE;
    if (resp == GTK_RESPONSE_ACCEPT && palette_chosen != NULL &&
        palette_chosen->invoke != NULL) {
        palette_chosen->invoke();
    }
}

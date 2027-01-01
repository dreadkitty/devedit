#include "appearance.h"

void devedit_appearance_add_class(GtkWidget *widget, const char *class_name)
{
    g_return_if_fail(GTK_IS_WIDGET(widget));
    g_return_if_fail(class_name != NULL);
    gtk_style_context_add_class(gtk_widget_get_style_context(widget), class_name);
}

void devedit_appearance_append_css(GString *css,
                                  const DevEditAppearancePalette *p)
{
    g_return_if_fail(css != NULL);
    g_return_if_fail(p != NULL);

    /* The application supplies the current palette so chrome follows theme changes. */
    g_string_append_printf(css,
        ".devedit-explorer { background-color: %s; color: %s; }\n"
        ".devedit-explorer treeview { background-color: %s; color: %s; }\n"
        ".devedit-explorer treeview:hover { background-color: %s; }\n"
        ".devedit-explorer treeview:selected { background-color: %s; color: %s; }\n"
        ".devedit-explorer-heading { color: %s; font-size: 10pt; font-weight: 600;"
        " padding: 12px 12px 8px 12px; }\n"
        ".devedit-explorer button { background-image: none; background-color: transparent;"
        " border: 1px solid transparent; border-radius: 5px; padding: 3px 6px; color: %s; }\n"
        ".devedit-explorer button:hover { background-color: %s; color: %s; }\n"
        ".devedit-explorer button:checked { background-color: %s; border-color: %s; color: %s; }\n",
        p->surface, p->text, p->surface, p->text, p->hover, p->overlay, p->text,
        p->muted, p->muted, p->hover, p->text, p->overlay, p->border, p->accent);

    /* Give the Explorer a clear hierarchy: quiet section header,
     * comfortably spaced rows, and an unmistakable selected item. */
    g_string_append_printf(css,
        ".devedit-explorer .explorer-header { background-color: %s;"
        " border-bottom: 1px solid %s; padding: 5px 8px; }\n"
        ".devedit-explorer .explorer-title { color: %s; font-size: 9pt;"
        " font-weight: 700; }\n"
        ".devedit-explorer treeview.view { background-color: %s; color: %s; }\n"
        ".devedit-explorer treeview.view row { min-height: 25px; }\n"
        ".devedit-explorer treeview.view cell { padding: 3px 5px; }\n"
        ".devedit-explorer treeview.view row:hover { background-color: %s; }\n"
        ".devedit-explorer treeview.view row:selected { background-color: %s;"
        " color: %s; }\n",
        p->surface, p->border, p->muted, p->surface, p->text,
        p->hover, p->overlay, p->text);

    g_string_append_printf(css,
        ".devedit-activity { background-color: %s; border-right: 1px solid %s;"
        " padding: 8px 3px; }\n"
        ".devedit-activity button { background-image: none; background-color: transparent;"
        " border: 1px solid transparent; border-radius: 6px; padding: 7px; color: %s; }\n"
        ".devedit-activity button:hover { background-color: %s; color: %s; }\n"
        ".devedit-activity button:checked { background-color: %s; border-color: %s; color: %s; }\n",
        p->surface, p->border, p->muted, p->hover, p->text, p->overlay, p->border, p->accent);

    /* Keyboard focus should be as visible as pointer hover, without
     * changing the resting appearance of compact icon controls. */
    g_string_append_printf(css,
        ".devedit-activity button:focus, .devedit-explorer button:focus,"
        " .devedit-status button:focus { background-color: %s;"
        " border-color: %s; }\n"
        ".devedit-tabs tab:focus { border-color: %s; }\n",
        p->hover, p->accent, p->accent);

    g_string_append_printf(css,
        ".devedit-tabs header { background-color: %s; border-bottom: 1px solid %s;"
        " padding: 2px 4px 0 4px; }\n"
        ".devedit-tabs tab { background-color: %s; border: 1px solid transparent;"
        " border-top: 2px solid transparent; border-radius: 6px 6px 0 0;"
        " padding: 5px 8px; margin: 2px 2px 0 2px; }\n"
        ".devedit-tabs tab:hover { background-color: %s; }\n"
        ".devedit-tabs tab:checked { background-color: %s; border-color: %s;"
        " border-top: 2px solid %s; }\n"
        ".devedit-tabs tab label { color: %s; }\n"
        ".devedit-tabs tab:checked label { color: %s; font-weight: 600; }\n"
        ".devedit-tabs tab button { background-image: none; background-color: transparent;"
        " border: 1px solid transparent; border-radius: 4px; min-width: 20px;"
        " min-height: 20px; padding: 1px; opacity: 0.72; }\n"
        ".devedit-tabs tab button:hover { background-color: %s; opacity: 1; }\n"
        ".devedit-tabs tab button:focus { border-color: %s; opacity: 1; }\n",
        p->surface, p->border, p->surface, p->hover, p->overlay, p->border,
        p->accent, p->muted, p->text, p->hover, p->accent);

    g_string_append_printf(css,
        ".devedit-explorer .workspace-empty-title { color: %s; font-size: 11pt;"
        " font-weight: 600; }\n"
        ".devedit-explorer .workspace-empty-hint { color: %s; font-size: 9pt;"
        " max-width: 260px; }\n",
        p->text, p->muted);

    g_string_append_printf(css,
        ".devedit-status { background-color: %s; border-top: 1px solid %s;"
        " padding: 3px 10px; }\n"
        ".devedit-status label { color: %s; font-size: 9pt; }\n"
        ".devedit-status .devedit-status-control { background-color: transparent;"
        " border-radius: 5px; padding: 2px 5px; }\n"
        ".devedit-status .devedit-status-control:hover { background-color: %s; }\n"
        ".devedit-status .devedit-status-control:focus { background-color: %s;"
        " outline: 1px solid %s; outline-offset: -1px; }\n"
        ".devedit-status button { background-image: none; background-color: transparent;"
        " border: 1px solid transparent; border-radius: 4px; padding: 2px 6px; color: %s; }\n"
        ".devedit-status button:hover { background-color: %s; color: %s; }\n"
        ".devedit-breadcrumb { background-color: %s; border-bottom: 1px solid %s;"
        " color: %s; padding: 5px 12px; font-size: 9pt; }\n",
        p->surface, p->border, p->muted, p->hover, p->accent, p->accent,
        p->muted, p->hover, p->text,
        p->bg, p->border, p->muted);
}

#include "themes.h"

#include "appearance.h"

const DevThemeDef dev_themes[DEV_N_THEMES] = {
  { "DevEdit Graphite", "devedit-graphite", TRUE,
    "#2e3436", "#252831", "#303440", "#424758", "#383d4d",
    "#e0e1eb", "#a2a6bc",
    "#8b9dff", "#4ec9b0",
    "#89d185", "#e5c07b", "#e06c75", "#61afef" },
  { "Dracula", "devedit-dracula", TRUE,
    "#282a36", "#21222c", "#383b4d", "#44475a", "#44475a",
    "#f8f8f2", "#6272a4",
    "#bd93f9", "#ff79c6",
    "#50fa7b", "#f1fa8c", "#ff5555", "#8be9fd" },
  { "Catppuccin Mocha", "devedit-catppuccin-mocha", TRUE,
    "#1e1e2e", "#181825", "#313244", "#45475a", "#45475a",
    "#cdd6f4", "#9399b2",
    "#89b4fa", "#cba6f7",
    "#a6e3a1", "#f9e2af", "#f38ba8", "#89dceb" },
  { "Nord", "devedit-nord", TRUE,
    "#2e3440", "#272c36", "#3b4252", "#434c5e", "#434c5e",
    "#d8dee9", "#7b88a1",
    "#88c0d0", "#81a1c1",
    "#a3be8c", "#ebcb8b", "#bf616a", "#81a1c1" },
  { "Tokyo Night", "devedit-tokyo-night", TRUE,
    "#1a1b26", "#16161e", "#24283b", "#3b4261", "#2f3548",
    "#c0caf5", "#7982a9",
    "#7aa2f7", "#bb9af7",
    "#9ece6a", "#e0af68", "#f7768e", "#7dcfff" },
  { "One Dark", "devedit-one-dark", TRUE,
    "#282c34", "#21252b", "#2c313c", "#3e4451", "#3e4451",
    "#abb2bf", "#7f848e",
    "#61afef", "#c678dd",
    "#98c379", "#e5c07b", "#e06c75", "#56b6c2" },
};

gchar *dev_theme_css(const DevThemeDef *t, gint font_size)
{
    GString *s = g_string_new(NULL);
    g_string_append_printf(s,
        "textview, sourceview { font-family: monospace; font-size: %dpt; }\n"
        "window { background-color: %s; color: %s; }\n",
        font_size, t->bg, t->text);
    g_string_append_printf(s,
        "menubar { background-color: %s; border-bottom: 1px solid %s; padding: 0; }\n"
        "menubar > menuitem { color: %s; padding: 6px 12px; border-radius: 0; }\n"
        "menubar > menuitem:hover { background-color: %s; color: %s; }\n",
        t->surface, t->border, t->muted, t->overlay, t->text);
    g_string_append_printf(s,
        "menu { background-color: %s; border: 1px solid %s; padding: 6px; }\n"
        "menu menuitem { color: %s; padding: 6px 12px; border-radius: 6px; }\n"
        "menu menuitem:hover { background-color: %s; color: %s; }\n"
        "menu menuitem:disabled { color: %s; }\n"
        "menu separator { background-color: %s; min-height: 1px; margin: 4px 8px; }\n",
        t->overlay, t->border, t->text, t->accent, t->bg, t->muted, t->border);
    g_string_append_printf(s,
        "toolbar { background-color: %s; border-bottom: 1px solid %s; padding: 4px 8px; }\n"
        "toolbar button, toolbar toolbutton { background-image: none;"
        " background-color: transparent; border: 1px solid transparent;"
        " border-radius: 6px; padding: 4px 6px; color: %s; }\n"
        "toolbar button:hover, toolbar toolbutton:hover { background-color: %s;"
        " border-color: %s; color: %s; }\n",
        t->surface, t->border, t->muted, t->overlay, t->border, t->text);
    /* Tabs: the active tab uses the editor background so it merges with the
     * text area; a 2px accent strip on top marks it (VS Code / Codium style). */
    g_string_append_printf(s,
        "notebook header { background-color: %s; border-bottom: 1px solid %s; }\n"
        "notebook tab { background-color: %s; border-radius: 0;"
        " border-top: 2px solid transparent; padding: 7px 14px; margin: 0; }\n"
        "notebook tab:hover { background-color: %s; }\n"
        "notebook tab:checked { background-color: %s; border-top: 2px solid %s; }\n"
        "notebook tab label { color: %s; }\n"
        "notebook tab:checked label { color: %s; font-weight: 600; }\n",
        t->surface, t->border, t->overlay, t->hover, t->bg, t->accent,
        t->muted, t->text);
    g_string_append_printf(s,
        "notebook tab button { background: transparent; border: none;"
        " border-radius: 4px; padding: 2px; min-width: 18px; min-height: 18px;"
        " color: %s; }\n"
        "notebook tab button:hover { background-color: %s; color: %s; }\n",
        t->muted, t->border, t->text);
    g_string_append_printf(s,
        "notebook > stack { background-color: %s; }\n"
        "scrolledwindow, viewport { background-color: %s; }\n"
        "list { background-color: %s; color: %s; }\n"
        "frame, .frame { border: 1px solid %s; }\n"
        "selection { background-color: %s; color: %s; }\n",
        t->bg, t->bg, t->surface, t->text, t->border, t->accent, t->bg);
    g_string_append_printf(s,
        "button { background-image: none; background-color: %s; color: %s;"
        " border: 1px solid %s; border-radius: 6px; padding: 5px 12px; }\n"
        "button:hover { background-color: %s; border-color: %s; color: %s; }\n"
        "button:active { background-color: %s; }\n"
        "button:checked { background-color: %s; border-color: %s; color: %s; }\n"
        "button:disabled { background-color: %s; color: %s;"
        " border-color: %s; opacity: 0.55; }\n",
        t->overlay, t->text, t->border, t->hover, t->accent, t->text,
        t->border, t->accent, t->accent, t->bg,
        t->surface, t->muted, t->border);
    g_string_append_printf(s,
        "entry { background-color: %s; color: %s; border: 1px solid %s;"
        " border-radius: 6px; padding: 5px 8px; }\n"
        "entry:focus { border-color: %s; }\n"
        "entry:disabled { color: %s; }\n"
        "entry selection { background-color: %s; color: %s; }\n",
        t->overlay, t->text, t->border, t->accent, t->muted, t->accent, t->bg);
    g_string_append_printf(s,
        "combobox button { padding: 4px 8px; }\n"
        "combobox arrow { color: %s; }\n"
        "checkbutton { color: %s; }\n"
        "checkbutton check { background-color: %s; border: 1px solid %s;"
        " border-radius: 4px; }\n"
        "checkbutton check:checked { background-color: %s;"
        " border-color: %s; color: %s; }\n"
        "radiobutton { color: %s; }\n",
        t->muted, t->muted, t->bg, t->border, t->accent, t->accent, t->bg, t->muted);
    g_string_append_printf(s,
        "scrollbar { background-color: transparent; border: none; }\n"
        "scrollbar trough { background-color: transparent; }\n"
        "scrollbar slider { background-color: %s; border-radius: 8px;"
        " min-width: 8px; min-height: 8px; margin: 2px; }\n"
        "scrollbar slider:hover { background-color: %s; }\n"
        "scrollbar slider:active { background-color: %s; }\n",
        t->border, t->muted, t->accent);
    g_string_append_printf(s,
        ".devedit-status { background-color: %s; border-top: 2px solid %s;"
        " padding: 4px 10px; }\n"
        ".devedit-status label { color: %s; font-size: 9pt; }\n"
        ".devedit-status .pos { font-family: monospace; color: %s; }\n"
        ".devedit-search { background-color: %s; border-bottom: 1px solid %s;"
        " padding: 8px 10px; }\n"
        ".devedit-search entry { min-width: 220px; }\n"
        ".devedit-count { color: %s; font-size: 9pt; font-family: monospace; }\n"
        ".devedit-err { color: %s; font-size: 9pt; }\n",
        t->overlay, t->accent, t->muted, t->text, t->surface, t->border,
        t->accent2, t->danger);
    g_string_append_printf(s,
        ".devedit-palette { background-color: %s; border: 1px solid %s;"
        " border-radius: 10px; }\n"
        ".devedit-palette entry { border-radius: 8px; margin: 8px; }\n"
        ".devedit-palette list { background-color: transparent; }\n"
        ".devedit-palette row { padding: 8px 12px; border-radius: 6px; }\n"
        ".devedit-palette row:hover { background-color: %s; }\n"
        ".devedit-palette row:selected { background-color: %s; color: %s; }\n"
        ".devedit-palette .accel { color: %s; font-size: 9pt; }\n",
        t->overlay, t->border, t->hover, t->accent, t->bg, t->muted);
    g_string_append_printf(s,
        "infobar.warning { background-color: %s; }\n"
        "infobar.warning label { color: #1b1b1b; }\n"
        "infobar.error { background-color: %s; }\n"
        "infobar.error label { color: #ffffff; }\n",
        t->warn, t->danger);
    g_string_append_printf(s,
        "tooltip { background-color: %s; color: %s; border: 1px solid %s;"
        " border-radius: 6px; padding: 6px 8px; }\n",
        t->overlay, t->text, t->border);
    g_string_append_printf(s,
        "dialog { background-color: %s; }\n"
        "dialog label { color: %s; }\n",
        t->bg, t->text);
    DevEditAppearancePalette palette = {
        t->bg, t->surface, t->overlay, t->border,
        t->hover, t->text, t->muted, t->accent
    };
    devedit_appearance_append_css(s, &palette);
    g_string_append_printf(s,
        ".devedit-topbar { background-color: %s; border-bottom: 1px solid %s; padding: 5px 12px; }\n"
        ".devedit-brand { background-image: none; background-color: transparent;"
        " border: none; box-shadow: none; color: %s; font-size: 12pt;"
        " font-weight: 700; padding: 3px 9px; border-radius: 6px; }\n"
        ".devedit-brand:hover { background-color: %s; }\n"
        ".devedit-topbar button { padding: 3px 9px; border-radius: 6px; }\n"
        ".devedit-hint { color: %s; font-size: 12pt; }\n",
        t->surface, t->border, t->accent, t->hover, t->muted);
    g_string_append_printf(s,
        ".devedit-minimap { border-left: 1px solid %s; }\n", t->border);
    return g_string_free(s, FALSE);
}

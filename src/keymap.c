/* turbomost: a Mattermost client on the widgets of bluerig.  GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "lib/global.h"
#include "lib/keybind.h"
#include "lib/widget.h"

#include "keymap.h"

typedef struct
{
    const char *action;
    const char *keys;
} binding_t;

/* the keys of the widgets, as bluerig has them */
static const binding_t dialog_keys[] = {
    { "Ok", "enter" },      { "Cancel", "f10; esc" }, { "Up", "up; left" },
    { "Down", "down; right" }, { "Refresh", "ctrl-l" },       { NULL, NULL },
};
static const binding_t menu_keys[] = {
    { "Left", "left" },     { "Right", "right" },   { "Up", "up" },
    { "Down", "down" },     { "PageUp", "pgup" },   { "PageDown", "pgdn" },
    { "Home", "home" },     { "End", "end" },       { "Enter", "enter" },
    { "Quit", "f10; esc" }, { NULL, NULL },
};
static const binding_t input_keys[] = {
    { "Home", "ctrl-a; home" },        { "End", "ctrl-e; end" },
    { "Left", "left" },                { "Right", "right" },
    { "WordLeft", "ctrl-left" },       { "WordRight", "ctrl-right" },
    { "MarkLeft", "shift-left" },      { "MarkRight", "shift-right" },
    { "MarkToHome", "shift-home" },    { "MarkToEnd", "shift-end" },
    { "Backspace", "backspace; ctrl-h" }, { "Delete", "delete; ctrl-d" },
    { "Store", "ctrl-insert" },        { "Cut", "shift-delete" },
    { "Paste", "shift-insert" },       { "DeleteToEnd", "ctrl-k" },
    { "Complete", "alt-tab" },         { NULL, NULL },
};
static const binding_t listbox_keys[] = {
    { "Up", "up; ctrl-p" },  { "Down", "down; ctrl-n" }, { "Top", "home" },
    { "Bottom", "end" },     { "PageUp", "pgup" },       { "PageDown", "pgdn" },
    { "Enter", "enter" },    { "Search", "ctrl-s" },     { NULL, NULL },
};
static const binding_t radio_keys[] = {
    { "Up", "up" }, { "Down", "down" }, { "Select", "space" }, { NULL, NULL },
};

static GArray *arrays[5];

/* --------------------------------------------------------------------------------------------- */

static const global_keymap_t *
keymap_make (int n, const binding_t *b)
{
    arrays[n] = g_array_new (TRUE, FALSE, sizeof (global_keymap_t));
    for (; b->action != NULL; b++)
    {
        char **keys = g_strsplit (b->keys, ";", -1);
        char **k;

        for (k = keys; *k != NULL; k++)
            keybind_cmd_bind (arrays[n], g_strstrip (*k), keybind_lookup_action (b->action));
        g_strfreev (keys);
    }
    return (const global_keymap_t *) arrays[n]->data;
}

/* --------------------------------------------------------------------------------------------- */

void
keymap_load (void)
{
    dialog_map = keymap_make (0, dialog_keys);
    menu_map = keymap_make (1, menu_keys);
    input_map = keymap_make (2, input_keys);
    listbox_map = keymap_make (3, listbox_keys);
    radio_map = keymap_make (4, radio_keys);
}

/* --------------------------------------------------------------------------------------------- */

void
keymap_free (void)
{
    size_t i;

    for (i = 0; i < G_N_ELEMENTS (arrays); i++)
        g_array_free (arrays[i], TRUE);
}

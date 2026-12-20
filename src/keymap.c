/* turbomost: a Mattermost client on the widgets of bluerig.  GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "lib/global.h"
#include "lib/fileloc.h"
#include "lib/keybind.h"
#include "lib/mcconfig.h"
#include "lib/strutil.h"
#include "lib/widget.h"

#include "keymap.h"

typedef struct
{
    const char *action;
    const char *keys;
} binding_t;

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
    { "Store", "alt-w; ctrl-insert" }, { "Cut", "shift-delete" },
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

/* Shift-F7 is F17 to the Linux console and F19 to xterm. */
static const binding_t chat_keys[] = {
    { "Help", "f1" },          { "Thread", "f3" },     { "Edit", "f4" },
    { "Reply", "f5" },         { "Emoji", "f6" },      { "Preview", "f9" },
    { "Quit", "f10" },         { "Cancel", "esc" },    { "Enter", "enter" },
    { "NewLine", "alt-enter; shift-enter" },           { "Up", "up" }, { "Down", "down" },
    { "Tab", "tab; shift-tab; ctrl-tab; ctrl-shift-tab; backtab" },
    { "Left", "left" },        { "Right", "right" },   { "PageUp", "pgup" },
    { "PageDown", "pgdn" },    { "Menu", "f2" },       { "Search", "f7" },
    { "Copy", "ctrl-insert; ctrl-c" }, { "Cut", "shift-delete; ctrl-x" },
    { "Delete", "f8; delete" },    { "NextUnread", "alt-n" },
    { "SearchAll", "shift-f7; f17; f19" }, { "PasteAny", "ctrl-v" },
    { "Attach", "alt-a" },     { "OpenFile", "alt-o" }, { "Files", "alt-f" },
    { "PinChannel", "alt-p" }, { "Members", "alt-m" },
    { "HistoryBack", "alt-left" }, { "HistoryForward", "alt-right" },
    { "NewMessages", "alt-u" }, { "React", "alt-r" },
    { "Threads", "alt-t" },
    { NULL, NULL },
};
static const binding_t feed_keys[] = {
    { "Up", "up" },            { "Down", "down" },     { "PageUp", "pgup" },
    { "PageDown", "pgdn" },    { "Top", "home" },      { "Bottom", "end" },
    { NULL, NULL },
};

static const binding_t emoji_keys[] = {
    { "Help", "f1" },          { "Left", "left" },     { "Right", "right" },
    { "Up", "up" },            { "Down", "down" },     { "Enter", "enter" },
    { NULL, NULL },
};

const global_keymap_t *chat_map = NULL;
const global_keymap_t *feed_map = NULL;
const global_keymap_t *emoji_map = NULL;

static const struct
{
    const char *section;
    const binding_t *keys;
    const global_keymap_t **map;
} sections[] = {
    { KEYMAP_SECTION_DIALOG, dialog_keys, &dialog_map },
    { KEYMAP_SECTION_MENU, menu_keys, &menu_map },
    { KEYMAP_SECTION_INPUT, input_keys, &input_map },
    { KEYMAP_SECTION_LISTBOX, listbox_keys, &listbox_map },
    { KEYMAP_SECTION_RADIO, radio_keys, &radio_map },
    { "chat", chat_keys, &chat_map },
    { "feed", feed_keys, &feed_map },
    { "emoji", emoji_keys, &emoji_map },
};

static GArray *arrays[G_N_ELEMENTS (sections)];

/* --------------------------------------------------------------------------------------------- */

static void
keymap_register_commands (void)
{
    static const char *const names[] = {
        "Thread", "Reply", "Emoji", "Preview", "NewLine",
        "NextUnread", "Skin", "ConnectionLog", "Notifications", "SearchAll",
        "Attach", "PasteAny", "OpenFile", "Files",
        "SignIn", "RemoveServer", "JoinChannel", "NewChannel", "DirectMessage", "LeaveChannel",
        "NotifyRules", "PinChannel", "Members", "HistoryBack", "HistoryForward", "NewMessages",
        "React", "Threads", "FollowThread", "MyStatus", "MarkUnread", "ViewFile", "ScheduleMessage", "Scheduled", "CopyLink", "CopyThreadLink", "CopyChannelLink", "ChannelInfo", "EditHeader", "ShowHeader", "Mentions",
        "PinMessage", "SaveMessage", "PinnedMessages", "SavedMessages",
    };
    guint i;

    for (i = 0; i < G_N_ELEMENTS (names); i++)
        if (keybind_register_action (names[i], NULL) != CK_PluginFirst + (long) i)
            g_error ("The command %s is taken", names[i]);
}

/* --------------------------------------------------------------------------------------------- */

static GArray *
keymap_make (mc_config_t *config, const char *section)
{
    GArray *keymap = g_array_new (TRUE, FALSE, sizeof (global_keymap_t));
    g_auto (GStrv) actions = mc_config_get_keys (config, section, NULL);
    char **action;

    for (action = actions; *action != NULL; action++)
    {
        const long command = keybind_lookup_action (*action);
        g_auto (GStrv) keys = mc_config_get_string_list (config, section, *action, NULL);
        char **key;

        for (key = keys; command != CK_IgnoreKey && key != NULL && *key != NULL; key++)
            keybind_cmd_bind (keymap, g_strstrip (*key), command);
    }
    return keymap;
}

/* --------------------------------------------------------------------------------------------- */

void
keymap_load (void)
{
    mc_config_t *config = mc_config_init (NULL, TRUE);
    g_autofree char *system_file =
        g_build_filename (mc_global.sysconfig_dir, GLOBAL_KEYMAP_FILE, (char *) NULL);
    g_autofree char *user_file = mc_config_get_full_path (GLOBAL_KEYMAP_FILE);
    guint i;

    keymap_register_commands ();

    for (i = 0; i < G_N_ELEMENTS (sections); i++)
    {
        const binding_t *b;

        for (b = sections[i].keys; b->action != NULL; b++)
            mc_config_set_string_raw (config, sections[i].section, b->action, b->keys);
    }
    // A key of a file replaces the default, an empty one removes it.
    (void) mc_config_read_file (config, system_file, TRUE, TRUE);
    (void) mc_config_read_file (config, user_file, TRUE, TRUE);

    for (i = 0; i < G_N_ELEMENTS (sections); i++)
    {
        arrays[i] = keymap_make (config, sections[i].section);
        *sections[i].map = (const global_keymap_t *) arrays[i]->data;
    }
    mc_config_deinit (config);
}

/* --------------------------------------------------------------------------------------------- */

char *
keymap_help (const global_keymap_t *keymap, const keymap_help_t *items)
{
    GString *help = g_string_new (NULL);
    const keymap_help_t *item;
    int width = 0, text_width = 0;

    for (item = items; item->text != NULL; item++)
    {
        const char *key = keybind_lookup_keymap_shortcut (keymap, item->command);

        if (key != NULL)
        {
            width = MAX (width, str_term_width1 (key));
            text_width = MAX (text_width, str_term_width1 (_ (item->text)));
        }
    }

    for (item = items; item->text != NULL; item++)
    {
        const char *key = keybind_lookup_keymap_shortcut (keymap, item->command);

        if (key == NULL)
            continue;
        // message () centers each line: equal lines keep the columns.
        if (help->len != 0)
            g_string_append_c (help, '\n');
        g_string_append (help, str_fit_to_term (key, width, J_LEFT));
        g_string_append (help, "  ");
        g_string_append (help, str_fit_to_term (_ (item->text), text_width, J_LEFT));
    }
    return g_string_free (help, FALSE);
}

/* --------------------------------------------------------------------------------------------- */

char *
keymap_hint (const global_keymap_t *keymap, long command, const char *separator, const char *text)
{
    const char *key = keybind_lookup_keymap_shortcut (keymap, command);

    return key != NULL ? g_strconcat (key, separator, text, (char *) NULL) : g_strdup (text);
}

/* --------------------------------------------------------------------------------------------- */

void
keymap_free (void)
{
    size_t i;

    for (i = 0; i < G_N_ELEMENTS (arrays); i++)
        g_array_free (arrays[i], TRUE);
}

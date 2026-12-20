/* turbomost: the menu of the chat. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "lib/global.h"
#include "lib/widget.h"

#include "src/chat/menu.h"
#include "src/keymap.h"

typedef struct
{
    const char *label;  // NULL for a separator
    long command;
} item_t;

static const item_t file_items[] = {
    { N_ ("&Sign in to a server..."), CK_ChatSignIn },
    { N_ ("&Remove server..."), CK_ChatRemoveServer },
    { NULL, CK_IgnoreKey },
    { N_ ("&Quit"), CK_Quit },
};
static const item_t message_items[] = {
    { N_ ("&Reply"), CK_ChatReply },
    { N_ ("Open &thread"), CK_ChatThread },
    { N_ ("Follow t&hread or not"), CK_ChatFollow },
    { N_ ("Mark as u&nread"), CK_ChatMarkUnread },
    { N_ ("Pin or &unpin"), CK_ChatPinPost },
    { N_ ("Sa&ve or unsave"), CK_ChatSavePost },
    { N_ ("React with emo&ji..."), CK_ChatReact },
    { N_ ("&Edit"), CK_Edit },
    { N_ ("&Copy text"), CK_Copy },
    { N_ ("Copy lin&k to message"), CK_ChatCopyLink },
    { N_ ("Cop&y link to thread"), CK_ChatCopyThreadLink },
    { N_ ("&Open attachment"), CK_ChatOpenFile },
    { N_ ("Vie&w file"), CK_ChatViewFile },
    { N_ ("&Delete..."), CK_Delete },
    { NULL, CK_IgnoreKey },
    { N_ ("&Find in this channel"), CK_Search },
    { N_ ("&Search all channels..."), CK_ChatSearchAll },
    { NULL, CK_IgnoreKey },
    { N_ ("Schedu&le message..."), CK_ChatSchedule },
    { N_ ("&Attach file..."), CK_ChatAttach },
    { N_ ("Paste p&icture"), CK_ChatPaste },
    { N_ ("E&moji..."), CK_ChatEmoji },
    { N_ ("Markdown &preview"), CK_ChatPreview },
};
static const item_t channel_items[] = {
    { N_ ("&Find by name"), CK_Find },
    { N_ ("Next &unread"), CK_ChatNextUnread },
    { N_ ("&Pin or unpin"), CK_ChatPin },
    { N_ ("Pinned &messages"), CK_ChatPinned },
    { N_ ("Copy lin&k"), CK_ChatCopyChannelLink },
    { N_ ("Edit &header..."), CK_ChatEditHeader },
    { NULL, CK_IgnoreKey },
    { N_ ("&Join channel..."), CK_ChatJoin },
    { N_ ("&Direct message..."), CK_ChatDirect },
    { N_ ("&New channel..."), CK_ChatNewChannel },
    { N_ ("&Leave channel..."), CK_ChatLeave },
    { NULL, CK_IgnoreKey },
    { N_ ("N&otifications..."), CK_ChatNotifyRules },
};
static const item_t view_items[] = {
    { N_ ("&Threads you follow"), CK_ChatThreads },
    { N_ ("&Files of the channel"), CK_ChatFiles },
    { N_ ("&Members of the channel"), CK_ChatMembers },
    { N_ ("Recent me&ntions"), CK_ChatMentions },
    { N_ ("Sa&ved messages"), CK_ChatSaved },
    { N_ ("Sc&heduled messages"), CK_ChatScheduled },
    { N_ ("Channel he&ader"), CK_ChatShowHeader },
    { NULL, CK_IgnoreKey },
    { N_ ("&Back"), CK_ChatBack },
    { N_ ("Forwa&rd"), CK_ChatForward },
    { N_ ("Ne&w messages"), CK_ChatNewMessages },
};
static const item_t options_items[] = {
    { N_ ("&My status..."), CK_ChatMyStatus },
    { N_ ("&Skin..."), CK_ChatSkin },
    { N_ ("&Learn keys..."), CK_LearnKeys },
};
static const item_t help_items[] = {
    { N_ ("&Keys"), CK_Help },
    { N_ ("&Connection log"), CK_ChatLog },
    { NULL, CK_IgnoreKey },
    { N_ ("&About"), CK_About },
};

/* --------------------------------------------------------------------------------------------- */

static GList *
menu_entries (const item_t *items, guint count)
{
    GList *entries = NULL;

    for (guint i = 0; i < count; i++)
        entries = g_list_append (entries, items[i].label != NULL
                                 ? menu_entry_new (_ (items[i].label), items[i].command)
                                 : menu_separator_new ());
    return entries;
}

/* --------------------------------------------------------------------------------------------- */

static char *
menu_shortcut (long command)
{
    return g_strdup (keybind_lookup_keymap_shortcut (chat_map, command));
}

/* --------------------------------------------------------------------------------------------- */

WMenuBar *
chat_menu_add (WDialog *dialog)
{
    WMenuBar *bar = menubar_new (NULL);

    dialog->get_shortcut = menu_shortcut;
    // The menus take their shortcuts from the owner of the bar.
    group_add_widget_autopos (GROUP (dialog), bar, WIDGET (bar)->pos_flags, NULL);

#define ADD(name, items)                                                                           \
    menubar_add_menu (bar, menu_new (name, menu_entries (items, G_N_ELEMENTS (items)), NULL))
    ADD (_ ("&File"), file_items);
    ADD (_ ("&Message"), message_items);
    ADD (_ ("&Channel"), channel_items);
    ADD (_ ("&View"), view_items);
    ADD (_ ("&Options"), options_items);
    ADD (_ ("&Help"), help_items);
#undef ADD

    return bar;
}

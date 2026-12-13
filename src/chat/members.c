/* turbomost: the members of the channel in the chat. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/chat/private.h"

/* --------------------------------------------------------------------------------------------- */

void
chat_members_update (void)
{
    g_autofree char *count = NULL;

    members_table_update (chat.members, chat.channel);
    chat_members_statuses ();
    if (members_table_count () != 0)
        count = g_strdup_printf ("%d", members_table_count ());
    tabset_set_note (chat.tabs, CHAT_TAB_MEMBERS, count);
    chat_layout ();
}

/* --------------------------------------------------------------------------------------------- */

/* The session tells that the members of a channel came, or did not. */
void
chat_members_changed (const channel_t *channel)
{
    if (channel != chat.channel)
        return;
    chat_members_update ();
    if (chat.session != NULL && chat.channel != NULL)
        mm_session_load_member_statuses (chat.session, chat.channel);
    // The members asked for to complete @ have come.
    chat_hints_update ();
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

/* The messages with the member selected */
void
chat_open_member (void)
{
    const member_t *member = members_table_current (chat.members);

    if (member == NULL)
        return;
    if (chat.session == NULL)
    {
        message (0, _ ("Direct message"), "%s", _ ("There is no connection in the demo."));
        return;
    }
    mm_session_direct (chat.session, member->id);
}

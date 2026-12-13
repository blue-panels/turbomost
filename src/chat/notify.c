/* turbomost: the notifications of the chat. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/chat/private.h"

/* --------------------------------------------------------------------------------------------- */

static char *chat_get_sound (void);

/* --------------------------------------------------------------------------------------------- */

/* The names of the rules in the settings */
static const char *const notify_names[] = { "default", "all", "mentions", "none" };

static notify_t
chat_notify_rule (const char *section, const char *key)
{
    // Getting a value that is not there would write it.
    g_autofree char *name = mc_config_has_param (mc_global.main_config, section, key)
        ? mc_config_get_string (mc_global.main_config, section, key, "") : NULL;

    for (guint i = 0; name != NULL && i < G_N_ELEMENTS (notify_names); i++)
        if (strcmp (name, notify_names[i]) == 0)
            return (notify_t) i;
    return NOTIFY_DEFAULT;
}

/* --------------------------------------------------------------------------------------------- */

/* The rule of the conversations that have none: only the mentions, until told otherwise */
notify_t
chat_common_rule (void)
{
    // Once there was a switch for all of them.
    if (mc_config_has_param (mc_global.main_config, CONFIG_APP_SECTION, "notifications")
        && !mc_config_get_bool (mc_global.main_config, CONFIG_APP_SECTION, "notifications", TRUE))
        return NOTIFY_NONE;
    return mc_config_has_param (mc_global.main_config, CONFIG_APP_SECTION, "notify")
        ? chat_notify_rule (CONFIG_APP_SECTION, "notify") : NOTIFY_MENTIONS;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_set_notify_rule (const char *section, const char *key, notify_t rule)
{
    if (rule == NOTIFY_DEFAULT)
        (void) mc_config_del_key (mc_global.main_config, section, key);
    else
        mc_config_set_string (mc_global.main_config, section, key, notify_names[rule]);
}

/* --------------------------------------------------------------------------------------------- */

/* The sound of a channel, NULL for that of all */
static char *
chat_own_sound (const char *id)
{
    return id != NULL && mc_config_has_param (mc_global.main_config, SOUND_SECTION, id)
        ? mc_config_get_string (mc_global.main_config, SOUND_SECTION, id, "") : NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* The list of the channels changed. */
void
chat_update_channels (chat_server_t *server)
{
    const GPtrArray *channels = mm_session_channels (server->session);

    server->version = mm_session_version (server->session);
    for (guint i = 0; i < channels->len; i++)
    {
        channel_t *channel = g_ptr_array_index ((GPtrArray *) channels, i);

        channel->notify = chat_notify_rule (NOTIFY_SECTION, channel->id);
        g_free (channel->sound);
        channel->sound = chat_own_sound (channel->id);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* The messages of a channel written to the user, as the badge of Mattermost counts them: those
   not read of a conversation with people, the mentions of a channel */
gint64
chat_personal_count (const channel_t *channel)
{
    return MAX (0, channel->type == 'D' || channel->type == 'G' || (channel->id == NULL && channel->name[0] == '@')
                       ? channel->unread : channel->mentions);
}

/* --------------------------------------------------------------------------------------------- */

/* What stands for a number of messages not read: ❶ to ❿, ❿ for more too; NULL for none */
const char *
chat_count_glyph (gint64 count)
{
    static char glyph[7];

    if (count <= 0)
        return NULL;
    glyph[g_unichar_to_utf8 (0x2775 + (gunichar) MIN (count, 10), glyph)] = '\0';
    return glyph;
}

/* --------------------------------------------------------------------------------------------- */

/* What stands for a number of other messages not read: ① to ⑩, ⑩ for more too; NULL for none */
const char *
chat_quiet_count_glyph (gint64 count)
{
    static char glyph[7];

    if (count <= 0)
        return NULL;
    glyph[g_unichar_to_utf8 (0x245f + (gunichar) MIN (count, 10), glyph)] = '\0';
    return glyph;
}

/* --------------------------------------------------------------------------------------------- */

/* The title of the window of the terminal: "(112) turbomost" for so many messages not read. There is
   room for the number itself. */
static void
chat_set_title (gint64 count)
{
    static char *shown = NULL;
    g_autofree char *title = count > 0 ? g_strdup_printf ("(%" G_GINT64_FORMAT ") turbomost", count)
                                       : g_strdup ("turbomost");
    g_autofree char *sequence = NULL;

    // The Linux console does not know the sequence and may show it as text.
    if (!mc_global.tty.xterm_flag || g_strcmp0 (title, shown) == 0)
        return;
    g_free (shown);
    shown = g_strdup (title);
    sequence = g_strconcat ("\033]2;", title, "\033\\", (char *) NULL);
    tty_raw_write (sequence, strlen (sequence));
}

/* --------------------------------------------------------------------------------------------- */

/* The messages written to the user in all the channels: in the title of the window, on the icon
   in the dock, and the icon in the panel. Those not read of a channel with no mention are many and
   of no one in particular: they are not counted. */
void
chat_show_unread (void)
{
    gint64 count = 0;

    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);
        const GPtrArray *channels = server->listed ? mm_session_channels (server->session) : NULL;

        for (guint j = 0; channels != NULL && j < channels->len; j++)
            count += chat_personal_count (g_ptr_array_index ((GPtrArray *) channels, j));
    }
    // The demo has channels of its own and no server.
    for (guint i = 0; chat.servers->len == 0 && i < chat.channels->len; i++)
        count += chat_personal_count (g_ptr_array_index (chat.channels, i));
    notifier_set_unread (count);
    chat_set_title (count);
}

/* --------------------------------------------------------------------------------------------- */

/* The title of the terminal is kept to be given back at the end. */
void
chat_title_begin (void)
{
    static const char push[] = "\033[22;0t";

    if (!mc_global.tty.xterm_flag)
        return;
    tty_raw_write (push, strlen (push));
    chat_set_title (0);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_title_end (void)
{
    static const char pop[] = "\033[23;0t";

    if (mc_global.tty.xterm_flag)
        tty_raw_write (pop, strlen (pop));
}

/* --------------------------------------------------------------------------------------------- */

/* A notification or the icon in the panel was clicked: go to the conversation. The key is the IDs of the channel and, for a
   reply, of the post and the thread. */
void
chat_notice_clicked (const char *key)
{
    g_auto (GStrv) ids = g_strsplit (key, " ", 3);
    g_autoptr (GPtrArray) all = g_ptr_array_new ();

    if (strcmp (key, TRAY_QUIT) == 0)
    {
        chat.dlg->ret_value = B_CANCEL;
        dlg_close (chat.dlg);
        return;
    }
    notifier_raise_window ();
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);
        const GPtrArray *channels = server->listed ? mm_session_channels (server->session) : NULL;

        for (guint j = 0; channels != NULL && j < channels->len; j++)
            g_ptr_array_add (all, g_ptr_array_index ((GPtrArray *) channels, j));
    }
    for (guint i = 0; i < all->len; i++)
    {
        const channel_t *channel = g_ptr_array_index (all, i);
        mctree_node_t *node;

        if (strcmp (channel->id, ids[0]) != 0
            || (node = chat_tree_find (chat.tree->root, channel)) == NULL)
            continue;
        chat_remember_place ();
        chat_open_node (node);
        if (ids[1] != NULL && ids[2] != NULL)
            chat_go_to_post (ids[1], ids[2]);
        else
        {
            // The log, the files and a thread would hide the messages.
            chat_show_tab (CHAT_TAB_MESSAGES);
            if (chat.showing_log)
                chat_toggle_log ();
            if (chat.thread_id != NULL)
                chat_set_thread (NULL);
            widget_select (WIDGET (chat.area));
        }
        break;
    }
    do_refresh ();
}

/* --------------------------------------------------------------------------------------------- */

void
chat_notice (const channel_t *channel, const mm_notice_t *notice)
{
    g_autofree char *common = chat_get_sound ();
    g_autofree char *key = notice->post_id != NULL && notice->root_id != NULL
        ? g_strdup_printf ("%s %s %s", channel->id, notice->post_id, notice->root_id)
        : g_strdup (channel->id);
    const mm_session_t *session = chat_session_of_channel (channel);

    // Asked not to be disturbed, the user has the counts alone.
    if (session != NULL && mm_session_own_status (session) == PERSON_DND)
        return;
    // Not every desktop plays the sound it is asked for.
    const gboolean played = sound_play (channel->sound != NULL ? channel->sound : common, NULL);

    notifier_show (key, notice->title, notice->body, played);
}

/* --------------------------------------------------------------------------------------------- */

static char *
chat_get_sound (void)
{
    return mc_config_has_param (mc_global.main_config, CONFIG_APP_SECTION, "sound")
        ? mc_config_get_string (mc_global.main_config, CONFIG_APP_SECTION, "sound", "")
        : g_strdup ("");
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_set_common_rule (notify_t rule)
{
    (void) mc_config_del_key (mc_global.main_config, CONFIG_APP_SECTION, "notifications");
    mc_config_set_string (mc_global.main_config, CONFIG_APP_SECTION, "notify", notify_names[rule]);
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (server->session != NULL)
            mm_session_set_notify_rule (server->session, rule);
    }
    chat_save_config ();
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_set_sound (const char *sound)
{
    if (*sound != '\0')
        mc_config_set_string (mc_global.main_config, CONFIG_APP_SECTION, "sound", sound);
    else
        (void) mc_config_del_key (mc_global.main_config, CONFIG_APP_SECTION, "sound");
    chat_save_config ();
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_set_channel_rule (const notify_entry_t *entry)
{
    if (entry->channel != NULL)
        entry->channel->notify = entry->rule;
    // A channel with an alert of its own has its name in magenta in the tree.
    chat_tree_refresh (chat_tree_current ());
    // The channels of the demo have no IDs.
    if (entry->id != NULL)
    {
        chat_set_notify_rule (NOTIFY_SECTION, entry->id, entry->rule);
        chat_save_config ();
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_set_own_sound (const notify_entry_t *entry)
{
    if (entry->channel != NULL)
    {
        g_free (entry->channel->sound);
        entry->channel->sound = g_strdup (entry->sound);
    }
    if (entry->id == NULL)
        return;
    if (entry->sound != NULL)
        mc_config_set_string (mc_global.main_config, SOUND_SECTION, entry->id, entry->sound);
    else
        (void) mc_config_del_key (mc_global.main_config, SOUND_SECTION, entry->id);
    chat_save_config ();
}

/* --------------------------------------------------------------------------------------------- */

void
chat_notify_rules (void)
{
    static const notify_actions_t actions = {
        chat_set_common_rule, chat_set_channel_rule, chat_set_own_sound,
        chat_get_sound, chat_set_sound
    };
    g_autoptr (GPtrArray) entries = g_ptr_array_new_with_free_func (notify_entry_free);
    g_autoptr (GHashTable) ids = g_hash_table_new (g_str_hash, g_str_equal);
    g_auto (GStrv) keys = mc_config_get_keys (mc_global.main_config, NOTIFY_SECTION, NULL);
    const channel_t *channel;

    for (guint i = 0; i < MAX (1, chat.servers->len); i++)
    {
        const chat_server_t *server =
            chat.servers->len != 0 ? g_ptr_array_index (chat.servers, i) : NULL;
        const GPtrArray *channels = server == NULL ? chat.channels
            : server->listed ? mm_session_channels (server->session) : NULL;

        for (guint j = 0; channels != NULL && j < channels->len; j++)
        {
            channel_t *each = g_ptr_array_index ((GPtrArray *) channels, j);

            g_ptr_array_add (entries, notify_entry_new (each, each->id,
                                                        chat_many_servers () ? server->name : NULL,
                                                        each->notify, each->sound));
            if (each->id != NULL)
                g_hash_table_add (ids, each->id);
        }
    }
    // Rules of channels left and of servers with no connection
    for (char **key = keys; key != NULL && *key != NULL; key++)
    {
        const notify_t rule = chat_notify_rule (NOTIFY_SECTION, *key);

        if (rule != NOTIFY_DEFAULT && !g_hash_table_contains (ids, *key))
        {
            g_autofree char *sound = chat_own_sound (*key);

            g_ptr_array_add (entries, notify_entry_new (NULL, *key, NULL, rule, sound));
        }
    }

    channel = notify_window_run (entries, chat_many_servers (),
                                 chat_common_rule (), chat.channel,
                                 &actions);
    if (channel != NULL)
    {
        mctree_node_t *node = chat_tree_find (chat.tree->root, channel);

        if (node != NULL)
            chat_open_node (node);
        widget_select (WIDGET (chat.area));
    }
}

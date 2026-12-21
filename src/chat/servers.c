/* turbomost: the servers of the chat and their channels. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/chat/private.h"

/* --------------------------------------------------------------------------------------------- */

static void chat_servers_changed (void);

/* --------------------------------------------------------------------------------------------- */

gboolean
chat_many_servers (void)
{
    return chat.servers->len > 1;
}

/* --------------------------------------------------------------------------------------------- */

chat_server_t *
chat_server_of_session (const mm_session_t *session)
{
    for (guint i = 0; session != NULL && i < chat.servers->len; i++)
    {
        chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (server->session == session)
            return server;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

mm_session_t *
chat_session_of_channel (const channel_t *channel)
{
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (server->session != NULL
            && g_ptr_array_find ((GPtrArray *) mm_session_channels (server->session), channel, NULL))
            return server->session;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

mm_session_t *
chat_log_session (void)
{
    return chat.showing_log && chat.log != NULL ? chat.log : chat.session;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_session_event (mm_event_t event, channel_t *channel, void *data)
{
    chat_server_t *server = data;

    // A configuration error can be reported synchronously during session creation.
    if (server->session == NULL)
        return;

    if (server->online != mm_session_online (server->session))
    {
        server->online = !server->online;
        chat_tree_refresh (chat_tree_current ());
        // What came meanwhile was not told of.
        if (server->online)
        {
            mm_session_load_threads (server->session);
            (void) mm_session_load_statuses (server->session, TRUE);
            // A channel not loaded is not asked for again, and the thread open may be of one.
            if (server->session == chat.session && chat.channel != NULL && chat.thread_id != NULL
                && !chat.channel->loaded)
                mm_session_thread (chat.session, chat.channel, chat.thread_id);
        }
    }
    if (event == MM_THREADS_CHANGED)
        chat_threads_changed (server);

    if (event == MM_EDITED || event == MM_EDIT_FAILED)
    {
        const gboolean current = chat_saving_edit ();
        g_autofree char *id = g_steal_pointer (&chat.saving_id);

        if (current)
        {
            textarea_set_read_only (chat.area, FALSE);
            if (event == MM_EDITED)
                chat_finish_edit ();
        }
        else if (event == MM_EDITED)
            g_hash_table_foreach_remove (chat.edits, chat_edit_has_id, id);
    }

    if (event == MM_TRACE && chat_showing_trace () && server->session == chat_log_session ())
        feed_changed (chat.feed);
    else if (event == MM_CHANNELS)
    {
        const GPtrArray *channels = mm_session_channels (server->session);

        // The user is known by now, and what mentions the user.
        if (server->session == chat.session)
            chat_feed_mentions ();
        const gboolean gone = chat.channel != NULL && chat.channel->gone;
        const gboolean changed = server->version != mm_session_version (server->session);

        server->listed = channels->len != 0;
        if (changed)
        {
            chat_update_channels (server);
            // There may be someone new in them.
            (void) mm_session_load_statuses (server->session, TRUE);
        }
        if (gone && chat.showing_threads)
            chat_set_thread (NULL);
        else if (chat.showing_threads)
            ;
        else if ((chat.channel == NULL || gone) && channels->len != 0)
            chat_select_channel (g_ptr_array_index ((GPtrArray *) channels, 0));
        else if (gone)
            chat_select_channel (NULL);
        if (gone)
            chat_servers_changed ();
        else if (changed)
            chat_tree_build ();
        else
            chat_tree_refresh (chat_tree_current ());
    }
    else if (event == MM_OPENED)
    {
        mctree_node_t *node;

        if (server->version != mm_session_version (server->session))
        {
            server->listed = TRUE;
            chat_update_channels (server);
            chat_tree_build ();
        }
        node = chat_tree_find (chat.tree->root, channel);
        if (node != NULL)
        {
            chat_open_node (node);
            widget_select (WIDGET (chat.area));
        }
    }
    else if (channel != NULL && channel == chat.channel)
    {
        if (event == MM_HISTORY)
            chat_show_feed ();
        else if (event == MM_OLDER_HISTORY)
            feed_history_changed (chat.feed);
        else if (event == MM_POST || event == MM_EDITED)
            feed_changed (chat.feed);
        if (chat.thread_id != NULL)
        {
            feed_changed (chat.thread_feed);
            chat_thread_seen (FALSE);
        }
        chat_threads_update ();
        chat_leave_deleted_thread ();
        chat_files_update ();
        if (event == MM_OLDER_HISTORY)
            chat_files_older ();
        if (chat.goto_id != NULL && feed_show_post (chat.thread_feed, chat.goto_id))
            g_clear_pointer (&chat.goto_id, g_free);
    }
    if (event == MM_CHANNEL_FAILED || event == MM_REACT_FAILED)
    {
        // Not from here, as with the files below.
        chat.notice_title = event == MM_REACT_FAILED ? _ ("React") : _ ("Channel");
        chat.notice = _ ("The server did not allow it, or there is no connection.");
        widget_idle (WIDGET (chat.dlg), TRUE);
    }
    if (event == MM_STATUSES_CHANGED)
        chat_statuses_changed ();
    // Most of it is in channels that are not shown: nothing is drawn for those.
    if (event == MM_TYPING && !chat_typing_changed ())
        return;
    if ((event == MM_COMMANDS_CAME || event == MM_OUTSIDERS_CAME) && server->session == chat.session)
        chat_hints_again ();
    if (event == MM_SCHEDULED_CHANGED)
    {
        if (chat.tree != NULL)
            chat_tree_build ();
        chat_scheduled_changed ();
    }
    if (event == MM_SCHEDULE_KEPT)
    {
        // Not from here, as with the files below.
        chat.notice_title = _ ("Scheduled message");
        chat.notice = _ ("The message was sent, but the server did not take away the scheduled one:\n"
                         "delete it in the list of the scheduled messages, or it is sent again.");
        widget_idle (WIDGET (chat.dlg), TRUE);
    }
    if (event == MM_SCHEDULE_FAILED)
    {
        const mm_refused_t *refused = mm_session_refused (server->session);

        chat_schedule_failed (channel, refused->root_id, refused->text, refused->files);
    }
    if (event == MM_COMMAND_FAILED)
    {
        const mm_refused_t *refused = mm_session_refused (server->session);

        chat_command_failed (channel, refused->root_id, refused->text, refused->unknown);
    }
    if (event == MM_GOTO)
        chat_go_to_address (server, mm_session_goto (server->session));
    if (event == MM_NOTICE)
        chat_notice (channel, mm_session_notice (server->session));
    if (event == MM_CHOICES)
        pick_window_update ();
    if (event == MM_LOCATED)
        chat_link_located (server);
    if (event == MM_PEOPLE)
        chat_members_changed (channel);
    if (event == MM_FOUND)
        search_window_update ();
    // What is read changes the marks of the mentions in the window, if it is open.
    if (event == MM_CHANNELS || event == MM_THREADS_CHANGED)
        search_window_marks_changed ();
    if (event == MM_FILE)
    {
        g_autofree char *cache = g_build_filename (mc_config_get_cache_path (), "files", NULL);
        const char *path = mm_session_downloaded (server->session);

        // What was saved elsewhere is not to be opened.
        if (g_str_has_prefix (path, cache)
            && !(attachment_viewable_file (path) && picture_window_arrived (path))
            && g_strcmp0 (path, chat.open_path) == 0)
        {
            // Not from here: a window would run inside the answer of the network.
            g_free (chat.show_path);
            chat.show_path = g_strdup (path);
            widget_idle (WIDGET (chat.dlg), TRUE);
        }
    }
    // A message moves its conversation with people to the top, as in Mattermost.
    if ((event == MM_POST || event == MM_CHANNELS) && chat.tree != NULL
        && !chat_tree_in_order (chat.tree->root))
        chat_tree_build ();
    if (event == MM_CHANNELS)
    {
        chat_show_unread ();
        // The header of the channel shown may have come or changed.
        chat_layout ();
    }
    // The feed drawn again is drawn over the list of hints.
    chat_hints_redraw ();
    // Not the chat alone: a window may be open over it.
    do_refresh ();
}

/* --------------------------------------------------------------------------------------------- */

/* Ask for a server; NULL if cancelled. */
static chat_server_t *
chat_pick_server (const char *title)
{
    Listbox *list = listbox_window_new ((int) chat.servers->len, 50, title, NULL);

    for (guint i = 0; i < chat.servers->len; i++)
    {
        chat_server_t *server = g_ptr_array_index (chat.servers, i);
        g_autofree char *line = g_strdup_printf (
            "%s: %s", server->name, server->session != NULL ? mm_session_status (server->session)
                                                            : _ ("no connection"));

        LISTBOX_APPEND_TEXT (list, 0, line, server, FALSE);
    }
    return listbox_run_with_data (list, chat_server_of_session (chat.session));
}

/* --------------------------------------------------------------------------------------------- */

void
chat_toggle_log (void)
{
    if (chat.session == NULL)
    {
        message (0, _ ("Connection log"), "%s", _ ("There is no connection in the demo."));
        return;
    }
    if (!chat.showing_log)
    {
        chat.log = NULL;
        if (chat_many_servers ())
        {
            const chat_server_t *server = chat_pick_server (_ ("Connection log"));

            if (server == NULL)
                return;
            chat.log = server->session;
        }
        chat_show_tab (CHAT_TAB_MESSAGES);
        if (chat.thread_id != NULL)
            chat_set_thread (NULL);
    }
    chat.showing_log = !chat.showing_log;
    chat_show_feed ();
    // The header of the channel goes with the channel, not over the log.
    chat_layout ();
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

void
chat_resume (void)
{
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (server->session != NULL)
            mm_session_resume (server->session);
    }
}

/* --------------------------------------------------------------------------------------------- */

void
chat_server_connect (chat_server_t *server)
{
    g_autofree char *token_file = servers_token_file (server->host);
    g_autofree char *cache = g_build_filename (mc_config_get_cache_path (), "http", (char *) NULL);

    server->session =
        mm_session_new (server->host, token_file, cache, chat_session_event, server, NULL);
    if (server->session == NULL)
        chat.connection_error = "Unable to start Mattermost HTTP transport.";
    else
    {
        mm_session_set_notify_rule (server->session,
                                    chat_common_rule ());
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_server_disconnect (chat_server_t *server)
{
    mm_session_t *session = g_steal_pointer (&server->session);

    server->listed = server->online = server->threads = FALSE;
    server->version = 0;
    if (session == NULL)
        return;

    g_ptr_array_set_size (chat.merged, 0);
    if (chat.log == session)
    {
        chat.log = NULL;
        chat.showing_log = FALSE;
    }
    if (chat.session == session)
    {
        chat_select_channel (NULL);
        chat.session = NULL;
        // No answer about a change of a message will come.
        g_clear_pointer (&chat.saving_id, g_free);
        textarea_set_read_only (chat.area, FALSE);
    }
    // The feed may show the log that goes.
    feed_set_posts (chat.feed, NULL);
    mm_session_free (session);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_server_free (gpointer data)
{
    chat_server_t *server = data;

    mm_session_free (server->session);
    g_free (server->host);
    g_free (server->name);
    g_free (server);
}

/* --------------------------------------------------------------------------------------------- */

chat_server_t *
chat_server_add (const char *host)
{
    chat_server_t *server = g_new0 (chat_server_t, 1);

    server->host = g_strdup (host);
    server->name = g_strdup (g_str_has_prefix (host, "https://") ? host + strlen ("https://") : host);
    if (g_str_has_suffix (server->name, "/"))
        server->name[strlen (server->name) - 1] = '\0';
    g_ptr_array_add (chat.servers, server);
    return server;
}

/* --------------------------------------------------------------------------------------------- */

/* The servers changed: show one that is there. */
static void
chat_servers_changed (void)
{
    for (guint i = 0; chat.channel == NULL && !chat.showing_threads && i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (chat.session == NULL)
            chat.session = server->session;
        if (server->listed)
            chat_select_channel (g_ptr_array_index (
                (GPtrArray *) mm_session_channels (server->session), 0));
    }
    chat_tree_build ();
    chat_show_feed ();
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

void
chat_sign_in (void)
{
    const int way = query_dialog (_ ("Sign in"), _ ("How do you sign in to the server?"), 0, 3,
                                  _ ("&Token of the browser"), _ ("&Password"), _ ("&Cancel"));
    g_autofree char *host = way == 0 ? login_run ("") : way == 1 ? login_password ("") : NULL;
    chat_server_t *server = NULL;

    if (host == NULL)
        return;
    if (chat.servers->len == 0)
    {
        message (0, _ ("Sign in"), "%s", _ ("Start turbomost again to leave the demo."));
        return;
    }

    for (guint i = 0; i < chat.servers->len; i++)
        if (servers_same (((chat_server_t *) g_ptr_array_index (chat.servers, i))->host, host))
            server = g_ptr_array_index (chat.servers, i);
    if (server != NULL)
        chat_server_disconnect (server);
    else
        server = chat_server_add (host);
    chat_server_connect (server);
    chat_servers_changed ();
}

/* --------------------------------------------------------------------------------------------- */

void
chat_remove_server (void)
{
    g_autoptr (GError) error = NULL;
    g_autofree char *question = NULL;
    chat_server_t *server;

    if (!chat_many_servers ())
    {
        message (0, _ ("Remove server"), "%s", _ ("There is no other server."));
        return;
    }
    server = chat_pick_server (_ ("Remove server"));
    if (server == NULL)
        return;
    question = g_strdup_printf (_ ("Remove the server and its token from this computer?\n\n%s"),
                                server->name);
    query_set_sel (1);
    if (query_dialog (_ ("Remove server"), question, D_ERROR, 2, _ ("&Remove"), _ ("&Cancel")) != 0)
        return;
    if (!servers_remove (server->host, &error))
    {
        message (D_ERROR, MSG_ERROR, "%s", _ ("Could not save the settings."));
        return;
    }

    // The main token may be now that of another server, which looks for it at its place.
    const gboolean was_main = g_ptr_array_index (chat.servers, 0) == server;

    chat_server_disconnect (server);
    g_ptr_array_remove (chat.servers, server);
    if (was_main)
    {
        chat_server_t *next = g_ptr_array_index (chat.servers, 0);

        chat_server_disconnect (next);
        chat_server_connect (next);
    }
    chat_servers_changed ();
}

/* --------------------------------------------------------------------------------------------- */

/* The session to ask for a channel; NULL if there is none. */
static mm_session_t *
chat_channel_session (const char *title)
{
    chat_server_t *server;

    if (chat.servers->len == 0)
    {
        message (0, title, "%s", _ ("There is no connection in the demo."));
        return NULL;
    }
    server = chat_many_servers () ? chat_pick_server (title) : g_ptr_array_index (chat.servers, 0);
    if (server == NULL)
        return NULL;
    if (server->session == NULL || !mm_session_ready (server->session))
    {
        message (D_ERROR, title, "%s", _ ("The server is not connected."));
        return NULL;
    }
    return server->session;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_pick_start (const char *term)
{
    mm_session_find (chat.pick, chat.pick_people, term);
}

/* --------------------------------------------------------------------------------------------- */

static const GPtrArray *
chat_pick_found (gboolean *busy)
{
    return mm_session_choices (chat.pick, busy);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_join (gboolean people)
{
    static const pick_source_t source = { chat_pick_start, chat_pick_found };
    const char *title = people ? _ ("Direct message") : _ ("Join channel");
    g_autofree char *id = NULL;

    chat.pick = chat_channel_session (title);
    if (chat.pick == NULL)
        return;
    chat.pick_people = people;
    id = pick_window_run (title, people ? _ ("Enter opens the messages") : _ ("Enter joins the channel"),
                          &source);
    if (id == NULL)
        return;
    if (people)
        mm_session_direct (chat.pick, id);
    else
        mm_session_join (chat.pick, id);
}

/* --------------------------------------------------------------------------------------------- */

/* The team of a new channel; NULL if cancelled */
static char *
chat_pick_team (const mm_session_t *session)
{
    g_autoptr (GPtrArray) ids = g_ptr_array_new ();
    GHashTable *teams = mm_session_teams (session);
    GHashTableIter iter;
    gpointer id, name;
    Listbox *list;
    int index;

    g_hash_table_iter_init (&iter, teams);
    if (g_hash_table_size (teams) == 1 && g_hash_table_iter_next (&iter, &id, &name))
        return g_strdup (id);
    if (g_hash_table_size (teams) == 0)
        return NULL;

    list = listbox_window_new ((int) g_hash_table_size (teams), 40, _ ("Team"), NULL);
    while (g_hash_table_iter_next (&iter, &id, &name))
    {
        g_ptr_array_add (ids, id);
        LISTBOX_APPEND_TEXT (list, 0, name, NULL, FALSE);
    }
    index = listbox_run (list);
    return index >= 0 ? g_strdup (g_ptr_array_index (ids, index)) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

void
chat_new_channel (void)
{
    mm_session_t *session = chat_channel_session (_ ("New channel"));
    g_autofree char *team = session != NULL ? chat_pick_team (session) : NULL;
    g_autofree char *name = NULL;
    gboolean private_channel = FALSE;
    quick_widget_t widgets[] = {
        QUICK_LABELED_INPUT (_ ("Name"), input_label_above, "", NULL, &name, NULL, FALSE, FALSE,
                             INPUT_COMPLETE_NONE),
        QUICK_CHECKBOX (_ ("&Private: only those invited"), &private_channel, NULL),
        QUICK_START_BUTTONS (TRUE, TRUE),
        QUICK_BUTTON (_ ("C&reate"), B_ENTER, NULL, NULL),
        QUICK_BUTTON (_ ("&Cancel"), B_CANCEL, NULL, NULL),
        QUICK_END,
    };
    quick_dialog_t dialog = {
        .rect = { -1, -1, 0, MIN (COLS, 50) },
        .title = _ ("New channel"),
        .widgets = widgets,
    };

    if (team == NULL || quick_dialog (&dialog) != B_ENTER)
        return;
    g_strstrip (name);
    if (*name == '\0' || g_utf8_strlen (name, -1) > 64)
        message (D_ERROR, _ ("New channel"), "%s", _ ("The name must have 1 to 64 letters."));
    else
        mm_session_create (session, team, name, private_channel);
}

/* --------------------------------------------------------------------------------------------- */
/* What the channel is about, over its messages in the web client; empty for none */

void
chat_edit_header (void)
{
    channel_t *channel = chat.showing_threads ? NULL : chat.channel;
    mm_session_t *session = channel != NULL ? chat_session_of_channel (channel) : NULL;
    const char *title = _ ("Channel header");
    g_autofree char *header = NULL;
    g_autofree char *before = NULL;

    if (channel == NULL)
    {
        message (0, title, "%s", _ ("Select a channel first."));
        return;
    }
    if (session == NULL)
    {
        message (0, title, "%s", _ ("The header of a channel of the demo cannot be changed."));
        return;
    }
    // Another may change it while the dialog is open: only what is changed here is sent.
    before = g_strdup (channel->header != NULL ? channel->header : "");
    // Lines and Markdown, as a message has them
    header = chat_edit_text (_ ("Edit header"), _ ("Channel header (Markdown allowed)"), before);
    if (header == NULL)
        return;
    g_strstrip (header);
    {
        g_autofree char *kept = g_strstrip (g_strdup (before));

        if (strcmp (header, kept) == 0)
            return;
    }
    if (g_utf8_strlen (header, -1) > 1024)
        message (D_ERROR, title, "%s", _ ("The header may have at most 1024 letters."));
    else if (chat_session_of_channel (channel) != session)
        message (D_ERROR, title, "%s", _ ("There is no connection."));
    else
    {
        // Another changed it while the dialog was open.
        const char *now = channel->header != NULL ? channel->header : "";

        if (strcmp (now, before) != 0)
        {
            g_autofree char *question = g_strdup_printf ("%s\n\n%s", _ ("Another has changed the header meanwhile:"),
                                                         *now != '\0' ? now : _ ("(none)"));

            query_set_sel (1);
            if (query_dialog (title, question, D_ERROR, 2, _ ("&Replace"), _ ("&Cancel")) != 0)
                return;
            if (chat_session_of_channel (channel) != session)
            {
                message (D_ERROR, title, "%s", _ ("There is no connection."));
                return;
            }
        }
        if (!mm_session_set_header (session, channel, header))
            message (D_ERROR, title, "%s", _ ("There is no connection."));
    }
}

/* --------------------------------------------------------------------------------------------- */

void
chat_leave (void)
{
    channel_t *channel = chat.channel;
    g_autofree char *question = NULL;

    if (chat.session == NULL || channel == NULL)
    {
        message (0, _ ("Leave channel"), "%s", _ ("There is no channel to leave."));
        return;
    }
    if (channel->type == 'D' || channel->type == 'G')
    {
        message (0, _ ("Leave channel"), "%s", _ ("Direct messages cannot be left."));
        return;
    }
    question = g_strdup_printf ("%s\n\n%s%s", _ ("Leave this channel?"), channel->name,
                                channel->type == 'P'
                                ? _ ("\n\nIt is private: to come back you must be invited.") : "");
    query_set_sel (1);
    if (query_dialog (_ ("Leave channel"), question, D_ERROR, 2, _ ("&Leave"), _ ("&Cancel")) != 0)
        return;
    // The network goes on while the question is asked.
    if (chat.channel == channel && chat.session != NULL)
        mm_session_leave (chat.session, channel);
}

/* turbomost: the threads followed, in place of the messages of a channel. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/chat/private.h"

/* --------------------------------------------------------------------------------------------- */

/* The threads of a server, those of the demo for NULL; NULL where there are none to be followed */
const GPtrArray *
chat_threads_of (const chat_server_t *server)
{
    if (server == NULL)
        return chat.servers->len == 0 ? chat.demo_threads : NULL;
    return server->session != NULL ? mm_session_threads (server->session) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

static const GPtrArray *
chat_threads_shown (void)
{
    return chat_threads_of (chat.session != NULL ? chat_server_of_session (chat.session) : NULL);
}

/* --------------------------------------------------------------------------------------------- */

static thread_t *
chat_thread_by_id (const char *id)
{
    const GPtrArray *threads = chat_threads_shown ();

    for (guint i = 0; threads != NULL && id != NULL && i < threads->len; i++)
    {
        thread_t *thread = g_ptr_array_index ((GPtrArray *) threads, i);

        if (strcmp (thread->id, id) == 0)
            return thread;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

static channel_t *
chat_thread_channel (const thread_t *thread)
{
    const chat_server_t *server = chat.session != NULL ? chat_server_of_session (chat.session) : NULL;
    const GPtrArray *channels = server != NULL ? mm_session_channels (server->session) : chat.channels;

    for (guint i = 0; i < channels->len; i++)
    {
        channel_t *channel = g_ptr_array_index ((GPtrArray *) channels, i);

        if (g_strcmp0 (channel->id != NULL ? channel->id : channel->name, thread->root->channel_id) == 0)
            return channel;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* The text of a message in one line */
static char *
chat_one_line (const post_t *post)
{
    g_autofree char *text = g_strdelimit (post_whole_text (post), "\n\t", ' ');

    if (*g_strstrip (text) == '\0' && post->files != NULL && post->files->len != 0)
    {
        g_free (text);
        text = g_strdup (((const post_file_t *) g_ptr_array_index (post->files, 0))->name);
    }
    text = message_emoji (text);
    return model_label (text);
}

/* --------------------------------------------------------------------------------------------- */

/* The initials of @name: the first letters of its first two words, as "IR" of "Irina R." */
static void
chat_initials (GString *line, const char *name)
{
    gunichar before = ' ';
    int taken = 0;

    for (const char *p = name; *p != '\0' && taken < 2; p = g_utf8_next_char (p))
    {
        const gunichar c = g_utf8_get_char (p);

        if (g_unichar_isspace (before) && g_unichar_isalnum (c))
        {
            g_string_append_unichar (line, g_unichar_toupper (c));
            taken++;
        }
        before = c;
    }
}

/* --------------------------------------------------------------------------------------------- */

/* The initials of those who wrote the replies. The time of the last reply here, if it is newer than the one the
   server told, goes to @time_ms. */
static char *
chat_thread_people (const thread_t *thread, const channel_t *channel, gint64 *time_ms)
{
    GString *line = g_string_new (NULL);

    for (guint i = 0; channel != NULL && i < channel->posts->len; i++)
    {
        const post_t *post = g_ptr_array_index (channel->posts, i);

        if (!post->deleted && !post->ephemeral && g_strcmp0 (post->root_id, thread->id) == 0)
            *time_ms = MAX (*time_ms, post->time_ms);
    }
    for (guint i = 0; i < thread->people->len; i++)
    {
        const char *id = g_ptr_array_index (thread->people, i);
        const char *name = chat.session != NULL ? mm_session_person (chat.session, id) : id;

        if (name != NULL)
        {
            if (line->len != 0)
                g_string_append (line, ", ");
            chat_initials (line, name);
        }
    }
    return g_string_free (line, FALSE);
}

/* --------------------------------------------------------------------------------------------- */

static const char *
chat_channel_glyph (const channel_t *channel)
{
    return channel->type == 'D' ? chat.glyph_direct : channel->type == 'G' ? chat.glyph_group
        : channel->type == 'O' ? chat.glyph_public : channel->type == 'P' ? chat.glyph_private : "";
}

/* --------------------------------------------------------------------------------------------- */

void
chat_threads_update (void)
{
    const GPtrArray *threads = chat_threads_shown ();
    g_autoptr (GDateTime) now = g_date_time_new_now_local ();
    GPtrArray *rows;

    if (!chat.showing_threads)
        return;
    rows = g_ptr_array_new_with_free_func (threads_row_free);
    for (guint i = 0; threads != NULL && i < threads->len; i++)
    {
        const thread_t *thread = g_ptr_array_index ((GPtrArray *) threads, i);
        const channel_t *channel = chat_thread_channel (thread);
        g_autoptr (GDateTime) time = NULL;
        gint64 time_ms = thread->last_reply_ms;
        threads_row_t *row;

        // The one open stays in the list of those not read, as it is read now.
        if (tabset_get_current (chat.thread_tabs) == CHAT_THREADS_UNREAD && thread->unread == 0
            && thread->mentions == 0 && g_strcmp0 (thread->id, chat.thread_id) != 0)
            continue;
        row = threads_row_new (thread->id);
        row->mark = thread->mentions > 0 ? g_strdup (chat_count_glyph (thread->mentions))
            : thread->unread > 0 ? g_strdup ("●") : NULL;
        row->author = model_label (thread->root->author);
        // A direct channel with the author is the author once more.
        if (channel != NULL && !(channel->type == 'D' && g_strcmp0 (channel->name, row->author) == 0))
        {
            const char *glyph = chat_channel_glyph (channel);

            row->channel = g_strconcat (glyph, *glyph != '\0' ? " " : "", channel->name, (char *) NULL);
        }
        else if (channel == NULL)
            row->channel = g_strdup ("?");
        row->text = chat_one_line (thread->root);
        row->people = chat_thread_people (thread, channel, &time_ms);
        row->replies = g_strdup_printf (">>> reply %d", (int) thread->replies);
        time = g_date_time_new_from_unix_local (time_ms / 1000);
        row->time = time == NULL ? g_strdup ("")
            : g_date_time_format (time, g_date_time_get_year (time) != g_date_time_get_year (now) ? "%d.%m.%Y"
                                  : g_date_time_get_day_of_year (time) == g_date_time_get_day_of_year (now)
                                  ? "%H:%M" : "%d.%m %H:%M");
        g_ptr_array_add (rows, row);
    }
    threads_list_set (chat.threads, rows);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
chat_threads_empty (void)
{
    return threads_list_current (chat.threads) == NULL;
}

/* --------------------------------------------------------------------------------------------- */

void
chat_threads_count (const chat_server_t *server, gint64 *unread, gint64 *mentions)
{
    const GPtrArray *threads = chat_threads_of (server);

    *unread = *mentions = 0;
    for (guint i = 0; threads != NULL && i < threads->len; i++)
    {
        const thread_t *thread = g_ptr_array_index ((GPtrArray *) threads, i);

        *unread += thread->unread;
        *mentions += thread->mentions;
    }
}

/* --------------------------------------------------------------------------------------------- */

void
chat_show_threads (const chat_server_t *server)
{
    if (chat.showing_threads && (server == NULL || server->session == chat.session))
        return;
    // No channel is read while the threads are shown.
    chat_select_channel (NULL);
    if (server != NULL)
        chat.session = server->session;
    // What mentions the user on this server
    chat_feed_mentions ();
    chat.showing_threads = TRUE;
    chat_threads_update ();
    chat_layout ();
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

/* Show the threads, from wherever the user is */
void
chat_go_to_threads (void)
{
    const chat_server_t *server = chat.session != NULL ? chat_server_of_session (chat.session) : NULL;
    const mctree_node_t *node;

    if (chat_threads_of (server) == NULL)
    {
        message (0, _ ("Threads"), "%s", _ ("This server has no threads to follow."));
        return;
    }
    chat_show_threads (server);
    node = chat_tree_threads (server);
    if (node != NULL)
        chat_tree_refresh (node);
    widget_select (WIDGET (chat.threads));
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

/* Open the thread selected beside the list */
void
chat_open_current_thread (void)
{
    g_autofree char *id = g_strdup (threads_list_current (chat.threads));
    const thread_t *thread = chat_thread_by_id (id);
    channel_t *channel = thread != NULL ? chat_thread_channel (thread) : NULL;

    if (thread == NULL)
        return;
    if (channel == NULL)
    {
        message (0, _ ("Threads"), "%s", _ ("The channel of this thread is not in the list."));
        return;
    }
    if (g_strcmp0 (chat.thread_id, id) == 0)
    {
        // What is written there stays.
        widget_select (chat.showing_md ? WIDGET (chat.preview) : WIDGET (chat.area));
        widget_draw (WIDGET (chat.dlg));
        return;
    }
    if (chat.thread_id != NULL)
        chat_set_thread (NULL);
    // The composer has the draft of the channel before that of the thread, which keeps it.
    chat.channel = channel;
    chat_restore_draft ();
    // The first message shows before the answer of the server.
    chat_set_thread (id);
}

/* --------------------------------------------------------------------------------------------- */

/* The thread open is closed: the list alone is there, and no channel. */
void
chat_threads_left (void)
{
    if (!chat.showing_threads || chat.thread_id != NULL)
        return;
    chat.channel = NULL;
    chat_restore_draft ();
    chat_threads_update ();
    chat_layout ();
    widget_select (WIDGET (chat.threads));
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

/* The thread open is read while the window has the focus, up to the last reply that is shown:
   those still on their way are not. */
void
chat_thread_seen (gboolean again)
{
    const gint64 until = widget_get_state (WIDGET (chat.thread_feed), WST_VISIBLE)
        ? feed_seen_until (chat.thread_feed) : 0;

    if (chat.thread_id == NULL || until == 0 || !tty_window_focused ())
        return;
    if (chat.session != NULL)
        mm_session_read_thread (chat.session, chat.thread_id, until, again);
    else
    {
        thread_t *thread = chat_thread_by_id (chat.thread_id);

        if (g_strcmp0 (chat.demo_kept_unread, chat.thread_id) == 0)
            return;
        if (thread == NULL || (thread->unread == 0 && thread->mentions == 0) || until < thread->last_reply_ms)
            return;
        thread->unread = thread->mentions = 0;
        chat_threads_update ();
        chat_tree_refresh (chat_tree_current ());
    }
}

/* --------------------------------------------------------------------------------------------- */

void
chat_threads_changed (chat_server_t *server)
{
    const gboolean there = chat_threads_of (server) != NULL;

    if (server->threads != there)
    {
        server->threads = there;
        chat_tree_build ();
    }
    else
        chat_tree_refresh (chat_tree_current ());
    if (server->session != chat.session)
        return;
    chat_threads_update ();
    chat_thread_seen (FALSE);
}

/* --------------------------------------------------------------------------------------------- */

/* Follow the thread open, or that of the message selected, or do not any more */
void
chat_follow_thread (void)
{
    // In the list of the threads it is the one selected there.
    const gboolean listed = widget_get_state (WIDGET (chat.threads), WST_VISIBLE)
        && (chat.thread_id == NULL || widget_get_state (WIDGET (chat.threads), WST_FOCUSED));
    const post_t *post = chat.thread_active || listed ? NULL : chat_selected_post ();
    const char *root = listed ? threads_list_current (chat.threads) : chat.thread_active ? chat.thread_id
        : post == NULL ? NULL : post->root_id != NULL ? post->root_id : post->id;
    const thread_t *thread = chat_thread_by_id (root);
    channel_t *channel = listed && thread != NULL ? chat_thread_channel (thread) : chat.channel;

    if (root == NULL || channel == NULL)
    {
        message (0, _ ("Follow thread"), "%s", _ ("Select a message first."));
        return;
    }
    chat_follow_root (root, channel);
}

/* --------------------------------------------------------------------------------------------- */

/* Follow the thread of @root in @channel, or do not any more */
void
chat_follow_root (const char *root, channel_t *channel)
{
    const thread_t *thread = chat_thread_by_id (root);
    g_autofree char *id = g_strdup (root);
    gboolean follow;

    if (chat.session == NULL || chat_threads_shown () == NULL)
    {
        message (0, _ ("Follow thread"), "%s", _ ("This server has no threads to follow."));
        return;
    }
    follow = thread == NULL;
    if (!mm_session_follow (chat.session, channel, id, follow))
        message (D_ERROR, _ ("Follow thread"), "%s", _ ("There is no connection."));
    else
        message (0, _ ("Follow thread"), "%s", follow ? _ ("You follow this thread now.")
                                                      : _ ("You do not follow this thread any more."));
}

/* --------------------------------------------------------------------------------------------- */

/* The thread @root of @channel is not read from the reply selected in it on, or from its last one */
void
chat_thread_mark_unread (const char *root, channel_t *channel)
{
    thread_t *thread = chat_thread_by_id (root);
    const post_t *selected = feed_selected_post (chat.thread_feed);
    const post_t *post = selected;

    if (thread == NULL)
    {
        message (0, _ ("Mark as unread"), "%s", _ ("Follow the thread first."));
        return;
    }
    for (guint i = 0; post == NULL && i < channel->posts->len; i++)
    {
        const post_t *reply = g_ptr_array_index (channel->posts, channel->posts->len - 1 - i);

        if (g_strcmp0 (reply->root_id, root) == 0 && !reply->deleted && !reply->ephemeral
            && reply->delivery == POST_DELIVERED)
            post = reply;
    }
    // The last one is on its way yet: not more than the user meant is marked.
    if (selected == NULL && (post == NULL ? thread->replies > 0 : post->time_ms < thread->last_reply_ms))
    {
        message (0, _ ("Mark as unread"), "%s", _ ("The replies are not here yet. Select one, or try again."));
        return;
    }
    if (post == NULL)
        post = thread->root;
    if (chat.session != NULL)
    {
        if (!mm_session_thread_unread (chat.session, root, post))
            message (D_ERROR, _ ("Mark as unread"), "%s", _ ("It cannot be marked now."));
        return;
    }
    thread->unread = MAX (thread->unread, 1);
    g_free (chat.demo_kept_unread);
    chat.demo_kept_unread = g_strdup (root);
    chat_threads_update ();
    chat_tree_refresh (chat_tree_current ());
}

/* --------------------------------------------------------------------------------------------- */

/* The time of the last reply of a thread followed, as the server told it; 0 for one not followed */
gint64
chat_thread_last_reply (const char *id)
{
    const thread_t *thread = chat_thread_by_id (id);

    return thread != NULL ? thread->last_reply_ms : 0;
}

/* --------------------------------------------------------------------------------------------- */

/* The first message of the thread @root of @channel saved, or not any more */
void
chat_save_thread (const char *root, channel_t *channel)
{
    const thread_t *thread = chat_thread_by_id (root);
    const post_t *post = NULL;

    for (guint i = 0; i < channel->posts->len && post == NULL; i++)
    {
        const post_t *other = g_ptr_array_index (channel->posts, i);

        if (g_strcmp0 (other->id, root) == 0)
            post = other;
    }
    chat_save_post (post != NULL ? post : thread != NULL ? thread->root : NULL);
}

/* --------------------------------------------------------------------------------------------- */

/* The threads of the demo, for TURBOMOST_DEMO=threads */
void
chat_demo_threads (void)
{
    if (g_strcmp0 (g_getenv ("TURBOMOST_DEMO"), "threads") != 0)
        return;
    chat.demo_threads = g_ptr_array_new_with_free_func (thread_free);
    for (guint i = 0; i < chat.channels->len; i++)
    {
        channel_t *channel = g_ptr_array_index (chat.channels, i);
        const post_t *root = NULL;
        thread_t *thread;
        post_t *reply;

        for (guint j = 0; j < channel->posts->len; j++)
        {
            const post_t *post = g_ptr_array_index (channel->posts, j);

            if (strcmp (post->text, "Кто сломал сборку?") == 0 || g_str_has_prefix (post->text, "make -j8"))
                root = post;
        }
        if (root == NULL)
            continue;
        thread = thread_new (root->id);
        thread->root = post_new (root->time_ms, root->author, root->text);
        thread->root->channel_id = g_strdup (channel->name);
        thread->replies = 1;
        thread->last_reply_ms = root->time_ms + 60000;
        g_ptr_array_add (thread->people, g_strdup ("anna"));
        // One not read, the user is named in it; the other is read and its reply is not here.
        if (g_ptr_array_index (chat.channels, 0) == channel)
        {
            thread->replies = 2;
            g_ptr_array_add (thread->people, g_strdup ("boris"));
        }
        else
        {
            thread->unread = 1;
            thread->mentions = 1;
            reply = post_new (thread->last_reply_ms, "anna", "Кажется, я :bug:");
            reply->id = g_uuid_string_random ();
            reply->root_id = g_strdup (root->id);
            g_ptr_array_add (channel->posts, reply);
        }
        g_ptr_array_insert (chat.demo_threads, 0, thread);
    }
}

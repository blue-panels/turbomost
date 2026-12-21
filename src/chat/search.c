/* turbomost: searching the chat, and its demo. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/chat/private.h"
#include "src/mentions.h"

/* --------------------------------------------------------------------------------------------- */

static channel_t *
channel_add (const char *name)
{
    channel_t *c = channel_new (name);
    g_ptr_array_add (chat.channels, c);
    return c;
}

/* --------------------------------------------------------------------------------------------- */

static GPtrArray *
chat_demo_members (void)
{
    GPtrArray *members = g_ptr_array_new_with_free_func (member_free);

    g_ptr_array_add (members, member_new ("anna", "anna", "Анна Иванова"));
    ((member_t *) g_ptr_array_index (members, 0))->display = g_strdup ("Анна И.");
    g_ptr_array_add (members, member_new ("boris", "boris", "Борис Петров (Боб)"));
    ((member_t *) g_ptr_array_index (members, 1))->display = g_strdup ("Борис П.");
    return members;
}

/* --------------------------------------------------------------------------------------------- */

void
chat_demo (void)
{
    const gint64 now = g_get_real_time () / 1000;
    channel_t *c;
    int i;

    c = channel_add ("# general");
    c->handle = g_strdup ("general");
    for (i = 0; i < 12; i++)
    {
        char *s = g_strdup_printf ("Старое сообщение %d, чтобы было что прокручивать.", i + 1);

        g_ptr_array_add (c->posts, post_new (now - 86400000 + i * 400000, i % 3 ? "anna" : "boris", s));
        g_free (s);
    }
    g_ptr_array_add (c->posts, post_new (now - 900000, "anna", "Всем привет! :wave:"));
    g_ptr_array_add (
        c->posts,
        post_new (now - 880000, "anna",
                  "Длинное сообщение проверяет перенос по словам: оно не помещается в одну строку "
                  "ленты и должно аккуратно продолжиться на следующей, не разрывая слова."));
    g_ptr_array_add (c->posts,
                     post_new (now - 400000, "boris", "make -j8\nninja: build stopped\n日本語 тоже"));

    c->members = chat_demo_members ();

    c = channel_add ("# dev");
    c->header = g_strdup ("**Сборка и релизы**: `make -j8`, вопросы в треды.\nДежурный: @boris");
    c->handle = g_strdup ("dev");
    // Messages not read, none of them to the user: a channel of many
    c->unread = 7;
    // Seen after the question and before the answer
    c->viewed_ms = now - 2950000;
    {
        // A mention of the user, long ago: Recent mentions finds it.
        g_autofree char *text = g_strdup_printf ("@%s, посмотри, пожалуйста, релиз до вечера", g_get_user_name ());

        g_autofree char *unread = g_strdup_printf ("@%s, и ещё один вопрос по релизу", g_get_user_name ());
        post_t *root = post_new (now - 3 * 86400000, "anna", text);
        post_t *reply = post_new (now - 2900000, "anna", unread);

        root->id = g_strdup ("demo-mention");
        g_ptr_array_add (c->posts, root);
        // Not read: in its thread, after the channel was seen last
        reply->root_id = g_strdup (root->id);
        g_ptr_array_add (c->posts, reply);
    }
    {
        // An alert of a webhook, as Grafana sends it
        post_t *alert = post_new (now - 3200000, "Grafana", "");
        post_attachment_t *a = g_new0 (post_attachment_t, 1);

        alert->webhook = alert->named = alert->bot = TRUE;
        a->color = g_strdup ("#d63232");
        a->title = g_strdup ("[FIRING:1] CosmosDB Throughput");
        a->link = g_strdup ("https://grafana.example.com/alert/1");
        a->text = g_strdup ("**Firing**\n\nValue: B=14200, C=1\nLabels:\n - alertname = Throughput\n"
                            " - cloud = yazure\n - grafana_folder = CVM\n - resource = cosmongo\n"
                            " - severity = high\n - team = platform\n - zone = last-label");
        a->footer = g_strdup ("Grafana v13.1.0");
        alert->attachments = g_ptr_array_new_with_free_func (post_attachment_free);
        g_ptr_array_add (alert->attachments, a);
        // A link that is no page of the web stays text.
        a = g_new0 (post_attachment_t, 1);
        a->color = g_strdup ("good");
        a->title = g_strdup ("Runbook");
        a->link = g_strdup ("more:runbook");
        g_ptr_array_add (alert->attachments, a);
        g_ptr_array_add (c->posts, alert);
    }
    {
        post_t *question = post_new (now - 3000000, "boris", "Кто сломал сборку?");
        post_t *answer = post_new (now - 2900000, "anna", "Вот, в общем канале:");

        // Reactions and a message quoted by its link, as Mattermost shows them
        question->reactions = g_ptr_array_new_with_free_func (post_reaction_free);
        g_ptr_array_add (question->reactions, post_reaction_new ("confused", "anna"));
        g_ptr_array_add (question->reactions, post_reaction_new ("+1", "anna"));
        (void) post_react (question, "confused", g_get_user_name (), TRUE, TRUE);
        answer->quote = g_new0 (post_quote_t, 1);
        answer->quote->user_id = g_strdup ("boris");
        answer->quote->author = g_strdup ("boris");
        answer->quote->time_ms = now - 3100000;
        answer->quote->text = g_strdup ("make -j8\nninja: build stopped");
        answer->quote->channel = g_strdup ("general");
        g_ptr_array_add (c->posts, question);
        g_ptr_array_add (c->posts, answer);
    }
    c->members = chat_demo_members ();
    // A message of anna not read yet
    channel_add ("@ anna")->unread = 1;

    for (guint j = 0; j < chat.channels->len; j++)
    {
        const channel_t *channel = g_ptr_array_index (chat.channels, j);

        for (guint k = 0; k < channel->posts->len; k++)
        {
            post_t *post = g_ptr_array_index (channel->posts, k);

            if (post->id == NULL)
                post->id = g_uuid_string_random ();
        }
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_demo_search (const char *terms)
{
    g_autoptr (fuzzy_t) fuzzy = fuzzy_new (terms);

    g_ptr_array_set_size (chat.found, 0);
    for (guint i = 0; i < chat.channels->len; i++)
    {
        channel_t *channel = g_ptr_array_index (chat.channels, i);

        for (guint j = 0; j < channel->posts->len; j++)
        {
            post_t *post = g_ptr_array_index (channel->posts, j);

            g_autofree char *text = post_whole_text (post);

            if (fuzzy_match (fuzzy, text) != FUZZY_NONE)
            {
                mm_found_t *found = g_new (mm_found_t, 1);

                found->channel = channel;
                found->post = post;
                g_ptr_array_insert (chat.found, 0, found);
            }
        }
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_search_start (const char *terms)
{
    // The session is about to free what it found before.
    g_ptr_array_set_size (chat.merged, 0);
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (server->session != NULL)
            mm_session_search (server->session, terms);
    }
    if (chat.session == NULL)
        chat_demo_search (terms);
}

/* --------------------------------------------------------------------------------------------- */

static gint
chat_found_newer (gconstpointer a, gconstpointer b)
{
    const gint64 first = (*(const mm_found_t *const *) a)->post->time_ms;
    const gint64 second = (*(const mm_found_t *const *) b)->post->time_ms;

    return first < second ? 1 : first > second ? -1 : 0;
}

/* --------------------------------------------------------------------------------------------- */

static const GPtrArray *
chat_search_found (gboolean *busy)
{
    *busy = FALSE;
    if (chat.session == NULL)
        return chat.found;

    g_ptr_array_set_size (chat.merged, 0);
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);
        const GPtrArray *found;
        gboolean searching = FALSE;

        if (server->session == NULL)
            continue;
        found = mm_session_found (server->session, &searching);
        *busy |= searching;
        for (guint j = 0; j < found->len; j++)
            g_ptr_array_add (chat.merged, g_ptr_array_index ((GPtrArray *) found, j));
    }
    g_ptr_array_sort (chat.merged, chat_found_newer);
    return chat.merged;
}

/* --------------------------------------------------------------------------------------------- */

/* Show a post of this channel among the messages. */
void
chat_go_to_post (const char *id, const char *root_id)
{
    // Not in the list of the threads, which has the channel of the one open
    if (chat.showing_threads)
        chat_select_channel (chat.channel);
    chat_show_tab (CHAT_TAB_MESSAGES);
    if (chat.showing_log)
        chat_toggle_log ();
    if (chat.thread_id != NULL)
        chat_set_thread (NULL);
    if (root_id == NULL && !chat_showing_trace () && feed_show_post (chat.feed, id))
        widget_select (WIDGET (chat.feed));
    else
    {
        // An old post or a reply is not in the feed: its thread can be loaded alone.
        chat_set_thread (root_id != NULL ? root_id : id);
        if (!feed_show_post (chat.thread_feed, id))
        {
            g_free (chat.goto_id);
            chat.goto_id = g_strdup (id);
        }
    }
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

/* The messages of the demo that mention the user, by the name */
static void
chat_demo_mentions (void)
{
    g_autofree char *name = g_strconcat ("@", g_get_user_name (), (char *) NULL);

    g_ptr_array_set_size (chat.found, 0);
    for (guint i = 0; i < chat.channels->len; i++)
    {
        channel_t *channel = g_ptr_array_index (chat.channels, i);

        for (guint j = 0; j < channel->posts->len; j++)
        {
            post_t *post = g_ptr_array_index (channel->posts, j);
            g_autofree char *text = post_whole_text (post);

            // Not the user's own, as the server has it
            if (g_strcmp0 (post->user_id, g_get_user_name ()) != 0 && mentions_in_text (text, name, FALSE))
            {
                mm_found_t *found = g_new (mm_found_t, 1);

                found->channel = channel;
                found->post = post;
                g_ptr_array_insert (chat.found, 0, found);
            }
        }
    }
}

/* --------------------------------------------------------------------------------------------- */

static guint chat_mentions_not_asked = 0;  // servers connecting or waiting when they were asked

/* The servers that could not be asked, or not all of whose answers came */
static guint
chat_mentions_left_out (void)
{
    guint left_out = chat_mentions_not_asked;

    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);

        left_out += server->session != NULL && mm_session_search_failed (server->session) != 0;
    }
    return left_out;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_mentions_start (const char *terms)
{
    (void) terms;
    // The session is about to free what it found before.
    g_ptr_array_set_size (chat.merged, 0);
    chat_mentions_not_asked = 0;
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (server->session == NULL || !mm_session_mentions (server->session))
            chat_mentions_not_asked++;
    }
    if (chat.session == NULL)
        chat_demo_mentions ();
}

/* --------------------------------------------------------------------------------------------- */

/* Whether the message found came after the user last read where it is: its thread, if the user
   follows it, else its channel; not, when that is not known */
static gboolean
chat_found_unread (const mm_found_t *found)
{
    const post_t *post = found->post;
    mm_session_t *session = found->channel != NULL ? chat_session_of_channel (found->channel) : NULL;
    const GPtrArray *threads = session != NULL && post->root_id != NULL ? mm_session_threads (session) : NULL;

    for (guint i = 0; threads != NULL && i < threads->len; i++)
    {
        const thread_t *thread = g_ptr_array_index ((GPtrArray *) threads, i);

        // Read whole, as told by another device, with no time: nothing of it is unread.
        if (g_strcmp0 (thread->id, post->root_id) == 0)
            return (thread->unread > 0 || thread->mentions > 0) && thread->viewed_ms > 0
                && post->time_ms > thread->viewed_ms;
    }
    return found->channel != NULL && (found->channel->unread > 0 || found->channel->mentions > 0)
        && found->channel->viewed_ms > 0 && post->time_ms > found->channel->viewed_ms;
}

/* --------------------------------------------------------------------------------------------- */

/* The search of the window closed is given up: nothing more is asked for it. */
static void
chat_search_stop (void)
{
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (server->session != NULL)
            mm_session_search_stop (server->session);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* The message chosen in a list of found ones, shown in its channel */
static void
chat_open_found (const mm_found_t *found)
{
    g_autoptr (GPtrArray) nodes = g_ptr_array_new ();
    g_autofree char *id = NULL;
    g_autofree char *root = NULL;

    id = g_strdup (found->post->id);
    root = g_strdup (found->post->root_id);
    chat_tree_collect (chat.tree->root, FALSE, nodes);
    for (guint i = 0; i < nodes->len; i++)
    {
        mctree_node_t *node = g_ptr_array_index (nodes, i);

        // Only a jump that happens is one to come back from.
        if (node->data == found->channel)
        {
            chat_remember_place ();
            chat_open_node (node);
        }
    }
    if (chat.channel != found->channel)
        return;

    chat_go_to_post (id, root);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_search_all (const char *text)
{
    static const search_source_t source = { .start = chat_search_start, .found = chat_search_found };
    const mm_found_t *found = search_window_run (text, &source);

    chat_search_stop ();
    if (found != NULL)
        chat_open_found (found);
}

/* --------------------------------------------------------------------------------------------- */

/* The messages that mention the user, on all the servers, newest first, as Recent mentions in the
   web client */
void
chat_mentions (void)
{
    static const search_source_t source = {
        .start = chat_mentions_start, .found = chat_search_found, .title = N_ ("Recent mentions"),
        .not_asked = chat_mentions_left_out, .unread = chat_found_unread, .nothing = N_ ("No mentions"),
    };
    search_source_t translated = source;
    const mm_found_t *found;

    translated.title = _ (source.title);
    translated.nothing = _ (source.nothing);
    found = search_window_run (NULL, &translated);
    chat_search_stop ();
    // The words that mention the user were asked for again.
    chat_feed_mentions ();
    if (found != NULL)
        chat_open_found (found);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_search (void)
{
    WFeed *feed = chat_active_feed ();

    if (!chat.thread_active)
        chat_show_tab (CHAT_TAB_MESSAGES);

    if (feed_search_text (feed) != NULL)
        feed_search_step (feed, -1);
    else if (widget_get_state (WIDGET (feed), WST_VISIBLE)
             && (feed == chat.thread_feed || !chat_showing_trace ()))
    {
        widget_select (WIDGET (feed));
        feed_search_start (feed);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* A key while the feed is searched. FALSE for a key that ends the search and has its usual use. */
gboolean
chat_search_key (int key)
{
    WFeed *feed = chat_active_feed ();

    switch (key)
    {
    case ESC_CHAR:
        feed_search_stop (feed, TRUE);
        widget_select (WIDGET (chat.area));
        return TRUE;
    case '\n':
    {
        g_autofree char *text = g_strdup (feed_search_text (feed));
        const gboolean found = feed_search_found (feed);

        feed_search_stop (feed, FALSE);
        if (!found && *text != '\0')
            chat_search_all (text);
        return TRUE;
    }
    case KEY_UP:
        feed_search_step (feed, -1);
        return TRUE;
    case KEY_DOWN:
        feed_search_step (feed, 1);
        return TRUE;
    default:
        if (key == KEY_BACKSPACE || (key >= ' ' && key < 256))
        {
            feed_search_key (feed, key);
            return TRUE;
        }
        if (keybind_lookup_keymap_command (chat_map, key) != CK_Search)
            feed_search_stop (feed, FALSE);
        return FALSE;
    }
}

/* --------------------------------------------------------------------------------------------- */

/* The messages of the demo that are so, in @channel or in all of them */
static void
chat_demo_marked (const channel_t *channel, gboolean saved)
{
    g_ptr_array_set_size (chat.found, 0);
    for (guint i = 0; i < chat.channels->len; i++)
    {
        channel_t *c = g_ptr_array_index (chat.channels, i);

        for (guint j = 0; channel == NULL || c == channel ? j < c->posts->len : FALSE; j++)
        {
            post_t *post = g_ptr_array_index (c->posts, j);

            if (!post->deleted && (saved ? post->saved : post->pinned))
            {
                mm_found_t *found = g_new (mm_found_t, 1);

                found->channel = c;
                found->post = post;
                g_ptr_array_insert (chat.found, 0, found);
            }
        }
    }
}

/* --------------------------------------------------------------------------------------------- */

static channel_t *chat_pinned_of = NULL;  // the channel whose pinned messages are listed

static void
chat_pinned_start (const char *terms)
{
    mm_session_t *session = chat_session_of_channel (chat_pinned_of);

    (void) terms;
    g_ptr_array_set_size (chat.merged, 0);
    chat_mentions_not_asked = 0;
    // What the other servers found before is not of this list: an empty search drops it.
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (server->session != NULL && server->session != session)
            mm_session_search (server->session, "");
    }
    if (session != NULL)
        chat_mentions_not_asked = !mm_session_pinned (session, chat_pinned_of);
    else if (chat.session == NULL)
        chat_demo_marked (chat_pinned_of, FALSE);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_saved_start (const char *terms)
{
    (void) terms;
    g_ptr_array_set_size (chat.merged, 0);
    chat_mentions_not_asked = 0;
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (server->session == NULL || !mm_session_saved (server->session))
            chat_mentions_not_asked++;
    }
    if (chat.session == NULL)
        chat_demo_marked (NULL, TRUE);
}

/* --------------------------------------------------------------------------------------------- */

/* A list of found messages under @title, empty with the footer @nothing; the one chosen is shown */
static void
chat_list_marked (void (*start) (const char *), const char *title, const char *nothing)
{
    const search_source_t source = {
        .start = start, .found = chat_search_found, .title = title,
        .not_asked = chat_mentions_left_out, .nothing = nothing,
    };
    const mm_found_t *found = search_window_run (NULL, &source);

    chat_search_stop ();
    if (found != NULL)
        chat_open_found (found);
}

/* --------------------------------------------------------------------------------------------- */

/* The messages pinned to the channel shown, as Pinned messages in the web client */
void
chat_pinned_posts (void)
{
    if (chat.channel == NULL || chat.showing_threads)
    {
        message (0, _ ("Pinned messages"), "%s", _ ("Open a channel first."));
        return;
    }
    chat_pinned_of = chat.channel;
    chat_list_marked (chat_pinned_start, _ ("Pinned messages"), _ ("No pinned messages"));
    chat_pinned_of = NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* The messages the user saved, on all the servers, as Saved messages in the web client */
void
chat_saved_posts (void)
{
    chat_list_marked (chat_saved_start, _ ("Saved messages"), _ ("No saved messages"));
}

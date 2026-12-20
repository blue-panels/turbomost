/* turbomost: the Mattermost session: its WebSocket. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/mm/private.h"

/* --------------------------------------------------------------------------------------------- */
static JsonObject *
mm_ws_object (JsonParser *parser, const char *payload)
{
    JsonNode *root;

    if (payload == NULL || !json_parser_load_from_data (parser, payload, -1, NULL))
        return NULL;
    root = json_parser_get_root (parser);
    return root != NULL && JSON_NODE_HOLDS_OBJECT (root) ? json_node_get_object (root) : NULL;
}

/* --------------------------------------------------------------------------------------------- */
static void
mm_ws_sync (mm_session_t *session)
{
    guint i;

    for (i = 0; i < session->channels->len; i++)
    {
        channel_t *channel = g_ptr_array_index (session->channels, i);

        if (channel->loaded)
            mm_sync_channel (session, channel);
    }
    if (session->ws_epoch > 1)
    {
        GHashTableIter iter;
        gpointer team;

        g_hash_table_iter_init (&iter, session->teams);
        while (g_hash_table_iter_next (&iter, &team, NULL))
        {
            g_autofree char *part = mm_url_part (team);
            mm_job_t *job = mm_queue (session, MM_RELIST,
                                      g_strdup_printf ("/users/me/teams/%s/channels", part), NULL,
                                      FALSE);

            job->team_id = g_strdup (team);
        }
        // Added on the server meanwhile
        mm_load_emoji (session);
    }
    // Saved or not on another device before the events came
    mm_load_saved (session);
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
static gboolean
mm_ws_mentioned (const char *payload, const char *user_id)
{
    g_autoptr (JsonParser) parser = json_parser_new ();
    JsonNode *root;
    JsonArray *array;
    guint i;

    if (payload == NULL || !json_parser_load_from_data (parser, payload, -1, NULL))
        return FALSE;
    root = json_parser_get_root (parser);
    if (root == NULL || !JSON_NODE_HOLDS_ARRAY (root))
        return FALSE;
    array = json_node_get_array (root);
    for (i = 0; i < json_array_get_length (array); i++)
    {
        JsonNode *node = json_array_get_element (array, i);

        if (json_node_get_value_type (node) == G_TYPE_STRING
            && g_strcmp0 (json_node_get_string (node), user_id) == 0)
            return TRUE;
    }
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */
static mm_job_t *
mm_active_view (mm_session_t *session, const channel_t *channel)
{
    mm_job_t *job = session->active;

    return job != NULL && job->operation == MM_VIEW && job->channel == channel ? job : NULL;
}

/* --------------------------------------------------------------------------------------------- */
/* The user came to a channel or went from one. FALSE for another event */

static gboolean
mm_ws_membership (mm_session_t *session, const char *event, JsonObject *root, JsonObject *data)
{
    JsonNode *node = json_object_get_member (root, "broadcast");
    JsonObject *broadcast = node != NULL && JSON_NODE_HOLDS_OBJECT (node)
        ? json_node_get_object (node) : NULL;
    const char *user = mm_json_string (data, "user_id");
    const char *id = mm_json_string (data, "channel_id");
    const gboolean added = strcmp (event, "user_added") == 0;
    const gboolean removed = strcmp (event, "user_removed") == 0;
    channel_t *channel;

    if (id == NULL && broadcast != NULL)
        id = mm_json_string (broadcast, "channel_id");

    if (added || removed || strcmp (event, "channel_deleted") == 0)
    {
        // Others come and go too. The one removed is told of the channel and not of the user.
        if (id == NULL || *id == '\0' || (added && g_strcmp0 (user, session->me) != 0)
            || (removed && user != NULL && strcmp (user, session->me) != 0))
        {
            channel = id != NULL && *id != '\0' ? mm_find_channel (session, id) : NULL;
            // The members shown are not those any more.
            if (channel != NULL && channel->members != NULL)
                mm_session_members (session, channel);
            return TRUE;
        }
    }
    else if (strcmp (event, "channel_created") != 0 && strcmp (event, "direct_added") != 0
             && strcmp (event, "group_added") != 0)
        return FALSE;

    channel = id != NULL && *id != '\0' ? mm_find_channel (session, id) : NULL;
    if (removed || strcmp (event, "channel_deleted") == 0)
    {
        if (channel != NULL)
            mm_drop_channel (session, channel);
    }
    else if (id != NULL && *id != '\0' && channel == NULL)
    {
        mm_fetch_channel (session, id, FALSE, FALSE, NULL);
        mm_start_next (session);
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
static void
mm_ws_message (mm_session_t *session, const char *payload)
{
    g_autoptr (JsonParser) parser = json_parser_new ();
    g_autoptr (JsonParser) post_parser = NULL;
    JsonObject *root = mm_ws_object (parser, payload);
    JsonNode *node;
    JsonObject *data, *object;
    const char *event, *id;
    channel_t *channel;
    post_t *post;

    if (root == NULL || session->stopped)
        return;
    event = mm_json_string (root, "event");
    if (mm_json_integer (root, "seq_reply") == 1)
    {
        if (g_strcmp0 (mm_json_string (root, "status"), "OK") != 0)
        {
            ws_worker_stop (session->ws);
            session->stopped = TRUE;
            mm_clear_queue (session);
            mm_status (session, "WebSocket authentication failed. Use File > Sign in.");
            return;
        }
        if (!session->ws_online)
        {
            session->ws_epoch++;
            // There may be others after a break.
            g_hash_table_remove_all (session->commands);
            session->statuses_at = 0;
            session->ws_seq = 0;
            mm_ws_sync (session);
        }
        session->ws_online = TRUE;
        session->ws_status = "WebSocket connected";
        return;
    }
    if (!session->ws_online)
        return;
    node = json_object_get_member (root, "data");
    if (event == NULL || node == NULL || !JSON_NODE_HOLDS_OBJECT (node))
        return;
    data = json_node_get_object (node);
    if (strcmp (event, "channel_viewed") == 0)
    {
        id = mm_json_string (data, "channel_id");
        channel = id != NULL ? mm_find_channel (session, id) : NULL;
        if (channel != NULL)
        {
            mm_job_t *view = mm_active_view (session, channel);

            channel->unread = 0;
            channel->mentions = 0;
            // Seen on another device
            mm_channel_seen (channel);
            if (view != NULL)
            {
                view->unread = 0;
                view->mentions = 0;
            }
            session->notify (MM_CHANNELS, NULL, session->notify_data);
        }
        return;
    }
    // Its header or name changed: the channel comes whole, as JSON in a string.
    if (strcmp (event, "channel_updated") == 0)
    {
        const char *text = mm_json_string (data, "channel");
        g_autoptr (JsonParser) channel_parser = json_parser_new ();
        JsonObject *updated = text != NULL ? mm_ws_object (channel_parser, text) : NULL;

        if (updated != NULL)
            mm_channel_updated (session, updated);
        return;
    }
    // A custom emoji added on the server: it comes whole, as JSON in a string.
    if (strcmp (event, "emoji_added") == 0)
    {
        const char *text = mm_json_string (data, "emoji");
        g_autoptr (JsonParser) emoji_parser = json_parser_new ();
        JsonObject *emoji = text != NULL ? mm_ws_object (emoji_parser, text) : NULL;

        if (emoji != NULL)
            mm_emoji_added (session, emoji);
        return;
    }
    // Saved or not any more, here or on another device: the preferences come as JSON in a string.
    if (strcmp (event, "preferences_changed") == 0 || strcmp (event, "preferences_deleted") == 0)
    {
        const char *text = mm_json_string (data, "preferences");
        g_autoptr (JsonParser) preferences_parser = json_parser_new ();
        JsonNode *top = text != NULL && json_parser_load_from_data (preferences_parser, text, -1, NULL)
            ? json_parser_get_root (preferences_parser) : NULL;

        if (top != NULL && JSON_NODE_HOLDS_ARRAY (top))
            mm_saved_told (session, json_node_get_array (top), event[12] == 'c');
        return;
    }
    // Marked not read here or on another device
    if (strcmp (event, "post_unread") == 0)
    {
        id = mm_json_string (data, "channel_id");
        channel = id != NULL ? mm_find_channel (session, id) : NULL;
        if (channel != NULL)
            mm_channel_unread_at (session, channel, data);
        return;
    }
    if (mm_ws_membership (session, event, root, data) || mm_ws_thread (session, event, root, data)
        || mm_ws_presence (session, event, root, data) || mm_ws_ephemeral (session, event, data)
        || mm_ws_scheduled (session, event, data))
        return;
    if (strcmp (event, "reaction_added") == 0 || strcmp (event, "reaction_removed") == 0)
    {
        mm_react (session, root, data, event[9] == 'a');
        return;
    }
    if (strcmp (event, "posted") != 0 && strcmp (event, "post_edited") != 0
        && strcmp (event, "post_deleted") != 0)
        return;

    post_parser = json_parser_new ();
    object = mm_ws_object (post_parser, mm_json_string (data, "post"));
    if (object != NULL && g_strcmp0 (mm_json_string (object, "type"), "system_ephemeral") == 0)
        return;
    id = object != NULL ? mm_json_string (object, "channel_id") : NULL;
    channel = id != NULL ? mm_find_channel (session, id) : NULL;
    if (channel == NULL && id != NULL && *id != '\0' && strcmp (event, "posted") == 0)
    {
        // The first message of someone new
        post = mm_json_post (object);
        if (post != NULL)
        {
            const char *sender = mm_json_string (data, "sender_name");
            g_autofree char *author = sender != NULL ? model_label (sender) : NULL;
            g_autofree char *whole = post_whole_text (post);
            g_autofree char *first = mm_notice_body (post->named ? post->author : author, whole);

            mm_fetch_channel (session, id, FALSE,
                              post->webhook || g_strcmp0 (post->user_id, session->me) != 0, first);
            post_free (post);
        }
        mm_start_next (session);
    }
    if (channel == NULL || (post = mm_json_post (object)) == NULL)
        return;
    post->deleted |= strcmp (event, "post_deleted") == 0;
    if (strcmp (event, "posted") == 0 && mm_typing_over (session, channel->id, post->root_id, post->user_id))
        session->notify (MM_TYPING, NULL, session->notify_data);
    if (post->deleted)
        mm_forget_threads (session, NULL, post->id);
    if (post->edit_ms == 0 && strcmp (event, "post_edited") == 0)
        post->edit_ms = post->update_ms;
    if (channel->sync_epoch == session->ws_epoch)
        channel->since_ms = MAX (channel->since_ms, post->update_ms);
    // What one's own webhook says is news too.
    const gboolean incoming = post->webhook || g_strcmp0 (post->user_id, session->me) != 0;
    g_autofree char *text = post_whole_text (post);
    g_autofree char *notice = mm_post_notice (session, channel, post);
    g_autofree char *post_id = g_strdup (post->id);
    g_autofree char *root_id = g_strdup (post->root_id);
    const gint64 time_ms = post->time_ms;
    const gboolean added = mm_merge_post (session, channel, post, NULL) && strcmp (event, "posted") == 0;

    if (added)
        channel->last_post_ms = MAX (channel->last_post_ms, time_ms);
    // Notes to oneself from another device come as the messages of others do: those from here
    // are in the list already. They are told of only where every message is.
    const gboolean to_self = !incoming && g_strcmp0 (channel->peer_id, session->me) == 0;

    if (added && (incoming || to_self))
    {
        channel->total_posts++;
        if (session->selected == channel && session->kept_unread != channel)
            mm_view (session, channel);
        else
        {
            gboolean mentioned = mm_ws_mentioned (mm_json_string (data, "mentions"), session->me);
            mm_job_t *view = mm_active_view (session, channel);

            channel->unread++;
            if (mentioned)
                channel->mentions++;
            if (view != NULL)
            {
                view->unread++;
                view->mentions += mentioned ? 1 : 0;
            }
            if (to_self ? channel->notify == NOTIFY_ALL : mm_session_notifies (session, channel, text, mentioned))
                mm_tell (session, channel, notice, post_id, root_id);
            session->notify (MM_CHANNELS, NULL, session->notify_data);
        }
    }
    session->notify (MM_POST, channel, session->notify_data);
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
static void
mm_ws_event (ws_event_t event, const char *payload, void *data)
{
    mm_session_t *session = data;
    const char *previous = session->ws_status;

    switch (event)
    {
    case WS_TEXT:
        mm_ws_message (session, payload);
        break;
    case WS_CONNECTING:
        if (session->ws_online)
            mm_presence_lost (session);
        session->ws_online = FALSE;
        session->ws_status = "Connecting WebSocket...";
        break;
    case WS_RETRYING:
        if (session->ws_online)
            mm_presence_lost (session);
        session->ws_online = FALSE;
        session->ws_status = "WebSocket reconnecting";
        break;
    case WS_REJECTED:
        session->stopped = TRUE;
        mm_clear_queue (session);
        mm_status (session, "WebSocket access denied. Use File > Sign in.");
        return;
    case WS_UNAVAILABLE:
        session->ws_status = "WebSocket unavailable";
        break;
    default:
        return;
    }
    if (session->ws_status != previous)
        session->notify (MM_STATUS, NULL, session->notify_data);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_start_ws (mm_session_t *session)
{
    g_autofree char *token = mm_api_read_token (session->token_file, NULL);
    g_autofree char *host = g_strdup (session->host + strlen ("https://"));
    g_autofree char *url = NULL;
    g_autofree char *challenge = NULL;

    if (token == NULL)
        return;
    if (g_str_has_suffix (host, "/"))
        host[strlen (host) - 1] = '\0';
    url = g_strdup_printf ("wss://%s/api/v4/websocket", host);
    challenge = mm_json_ws_challenge (token);
    session->ws = ws_worker_new (url, challenge, mm_ws_event, session);
    if (session->ws == NULL)
        session->ws_status = "WebSocket unavailable";
}

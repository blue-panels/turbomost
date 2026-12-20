/* turbomost: the Mattermost session: posts and files. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/mm/private.h"

/* --------------------------------------------------------------------------------------------- */
void
mm_view (mm_session_t *session, channel_t *channel)
{
    mm_job_t *job;

    // Marked not read, it stays so while it is shown.
    if (session->kept_unread == channel)
        return;
    job = mm_queue (session, MM_VIEW, g_strdup ("/channels/members/me/view"), mm_json_view_body (channel->id), FALSE);
    job->channel = channel;
    mm_channel_seen (channel);
}

/* --------------------------------------------------------------------------------------------- */
/* Seen now: the messages to come are the new ones. In the time of the server, which the messages
   have, the time of the newest of them; the clock here only for a channel with none loaded. */
void
mm_channel_seen (channel_t *channel)
{
    gint64 newest = 0;

    for (guint i = 0; i < channel->posts->len; i++)
    {
        const post_t *post = g_ptr_array_index (channel->posts, i);

        if (!post->ephemeral)
            newest = MAX (newest, post->time_ms);
    }
    channel->viewed_ms = MAX (channel->viewed_ms, newest > 0 ? newest : g_get_real_time () / 1000);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_channel_unread_at (mm_session_t *session, channel_t *channel, JsonObject *object)
{
    channel->unread = MAX (0, channel->total_posts - MAX (0, mm_json_integer (object, "msg_count")));
    channel->mentions = MAX (0, mm_json_integer (object, "mention_count"));
    channel->viewed_ms = MAX (0, mm_json_integer (object, "last_viewed_at"));
    session->notify (MM_CHANNELS, NULL, session->notify_data);
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_mark_unread (mm_session_t *session, channel_t *channel, const post_t *post)
{
    g_autofree char *me = NULL;
    g_autofree char *id = NULL;
    mm_job_t *job;
    gint64 unread = 0;

    if (channel == NULL || channel->id == NULL || channel->gone || post == NULL || post->id == NULL
        || post->ephemeral || post->delivery != POST_DELIVERED || session->me == NULL || !session->ready || !mm_available (session))
        return FALSE;
    me = mm_url_part (session->me);
    id = mm_url_part (post->id);
    // Not saying that threads are known, the server marks the channel, from a reply too, as the
    // feed of the channel has it, and not the thread of the reply.
    job = mm_queue (session, MM_UNREAD, g_strdup_printf ("/users/%s/posts/%s/set_unread", me, id),
                    g_strdup ("{}"), FALSE);
    job->channel = channel;
    // At once, as the server will tell: the messages of the others from this one on
    for (guint i = 0; i < channel->posts->len; i++)
    {
        const post_t *other = g_ptr_array_index (channel->posts, i);

        if (other->time_ms >= post->time_ms && !other->ephemeral && !other->deleted
            && g_strcmp0 (other->user_id, session->me) != 0)
            unread++;
    }
    channel->unread = MAX (unread, 1);
    channel->viewed_ms = post->time_ms - 1;
    session->kept_unread = channel;
    session->notify (MM_CHANNELS, NULL, session->notify_data);
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_sync_channel (mm_session_t *session, channel_t *channel)
{
    g_autofree char *id = mm_url_part (channel->id);
    mm_job_t *job = mm_queue (session, MM_SYNC,
                              g_strdup_printf ("/channels/%s/posts?since=%" G_GINT64_FORMAT,
                                               id, MAX (G_GINT64_CONSTANT (1), channel->since_ms)),
                              NULL, FALSE);

    job->channel = channel;
}

/* --------------------------------------------------------------------------------------------- */
/* The length keeps one ID and name apart from another that reads the same together. */
static char *
mm_asked_key (const char *post_id, const char *name)
{
    return g_strdup_printf ("%zu %s %s", strlen (post_id), post_id, name);
}

/* --------------------------------------------------------------------------------------------- */
static mm_asked_t *
mm_asked_reaction (const mm_session_t *session, const char *post_id, const char *name)
{
    g_autofree char *key = mm_asked_key (post_id, name);

    return g_hash_table_lookup (session->asked, key);
}

/* --------------------------------------------------------------------------------------------- */
/* The reactions as the server has them: the own ones are marked, and those asked for and not
   answered yet are shown as they are wanted. */
static void
mm_take_reactions (mm_session_t *session, post_t *post)
{
    GHashTableIter iter;
    gpointer value;

    for (guint i = 0; post->reactions != NULL && i < post->reactions->len; i++)
    {
        post_reaction_t *each = g_ptr_array_index (post->reactions, i);

        each->own = g_strcmp0 (each->user_id, session->me) == 0;
    }
    g_hash_table_iter_init (&iter, session->asked);
    while (g_hash_table_iter_next (&iter, NULL, &value))
    {
        mm_asked_t *asked = value;

        if (g_strcmp0 (asked->post_id, post->id) != 0)
            continue;
        asked->confirmed = post_has_own_reaction (post, asked->name);
        (void) post_react (post, asked->name, session->me, TRUE, asked->wanted);
    }
}

/* --------------------------------------------------------------------------------------------- */
void
mm_add_posts (mm_session_t *session, const mm_job_t *job, GPtrArray *posts)
{
    g_autoptr (GHashTable) ids = g_hash_table_new (g_str_hash, g_str_equal);
    channel_t *channel = job->channel;
    guint i, insert = 0;
    const guint count = posts->len;
    char *oldest = count != 0
        ? g_strdup (((const post_t *) g_ptr_array_index (posts, 0))->id) : NULL;

    while (posts->len != 0)
    {
        post_t *post = g_ptr_array_steal_index (posts, 0);
        gboolean duplicate = FALSE;
        const char *author = g_hash_table_lookup (session->users, post->user_id);

        mm_post_saved (session, post);

        if (job->operation == MM_POSTS)
            channel->since_ms = MAX (channel->since_ms, post->update_ms);

        for (i = 0; i < channel->posts->len; i++)
        {
            const post_t *existing = g_ptr_array_index (channel->posts, i);

            if (!existing->ephemeral && g_strcmp0 (existing->id, post->id) == 0)
            {
                duplicate = TRUE;
                break;
            }
        }
        if (duplicate)
        {
            mm_merge_post (session, channel, post, NULL);
            insert = MAX (insert, i + 1);
            continue;
        }

        if (author != NULL)
            (void) post_set_author (post, author);
        else
            g_hash_table_add (ids, post->user_id);
        mm_name_quote (session, post->quote, ids);
        mm_take_reactions (session, post);
        // Live events may have cached posts on either side of this one.
        while (insert < channel->posts->len
               && ((const post_t *) g_ptr_array_index (channel->posts, insert))->time_ms < post->time_ms)
            insert++;
        g_ptr_array_insert (channel->posts, (gint) insert++, post);
    }

    channel->loading = FALSE;
    channel->loaded = TRUE;
    if (job->operation == MM_POSTS)
    {
        channel->sync_epoch = job->epoch;
        // The page may predate the current connection.
        if (session->ws_online && job->epoch != session->ws_epoch)
            mm_sync_channel (session, channel);
    }
    channel->older = count >= 60 && g_strcmp0 (oldest, channel->oldest_id) != 0;
    if (oldest != NULL)
    {
        g_free (channel->oldest_id);
        channel->oldest_id = oldest;
    }
    session->notify (job->operation == MM_BEFORE ? MM_OLDER_HISTORY : MM_HISTORY,
                     channel, session->notify_data);
    mm_queue_users (session, ids);
    if (job->operation == MM_POSTS && session->selected == channel)
        mm_view (session, channel);
}

/* --------------------------------------------------------------------------------------------- */
post_t *
mm_find_post (channel_t *channel, const char *id, const char *pending_id)
{
    post_t *pending = NULL;
    guint i;

    for (i = 0; i < channel->posts->len; i++)
    {
        post_t *post = g_ptr_array_index (channel->posts, i);

        // One for the user alone is no message of the channel.
        if (post->ephemeral)
            continue;
        if (id != NULL && g_strcmp0 (post->id, id) == 0)
            return post;
        if (pending_id != NULL && *pending_id != '\0' && g_strcmp0 (post->pending_id, pending_id) == 0)
            pending = post;
    }
    return pending;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_insert_post (channel_t *channel, post_t *post)
{
    guint i;

    for (i = 0; i < channel->posts->len; i++)
    {
        const post_t *next = g_ptr_array_index (channel->posts, i);

        if (next->time_ms > post->time_ms)
            break;
    }
    g_ptr_array_insert (channel->posts, (gint) i, post);
}

/* --------------------------------------------------------------------------------------------- */
/* The server time of a sent post can differ from the local time it was placed by. */

void
mm_set_post_time (channel_t *channel, post_t *post, gint64 time_ms)
{
    guint index;

    post->time_ms = time_ms;
    if (g_ptr_array_find (channel->posts, post, &index))
        mm_insert_post (channel, g_ptr_array_steal_index (channel->posts, index));
}

/* --------------------------------------------------------------------------------------------- */
/* The name of the one quoted; one not known yet goes to the IDs to be asked for. */
void
mm_name_quote (mm_session_t *session, post_quote_t *quote, GHashTable *ids)
{
    const char *name = quote != NULL ? g_hash_table_lookup (session->users, quote->user_id) : NULL;

    if (quote == NULL || quote->named)
        return;
    if (name == NULL)
    {
        g_hash_table_add (ids, quote->user_id);
        return;
    }
    g_free (quote->author);
    quote->author = g_strdup (name);
}

/* --------------------------------------------------------------------------------------------- */
/* reaction_added and reaction_removed: the reaction is a JSON string of its own. */
void
mm_react (mm_session_t *session, JsonObject *root, JsonObject *data, gboolean added)
{
    JsonNode *node = json_object_get_member (root, "broadcast");
    JsonObject *broadcast = node != NULL && JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
    const char *text = mm_json_string (data, "reaction");
    g_autoptr (JsonParser) parser = json_parser_new ();
    JsonObject *reaction;
    const char *post_id, *user_id, *name, *channel_id;
    mm_asked_t *asked;
    channel_t *channel;
    post_t *post;

    if (text == NULL || !json_parser_load_from_data (parser, text, -1, NULL)
        || !JSON_NODE_HOLDS_OBJECT (json_parser_get_root (parser)))
        return;
    reaction = json_node_get_object (json_parser_get_root (parser));
    post_id = mm_json_string (reaction, "post_id");
    user_id = mm_json_string (reaction, "user_id");
    name = mm_json_string (reaction, "emoji_name");
    channel_id = broadcast != NULL ? mm_json_string (broadcast, "channel_id") : NULL;
    channel = channel_id != NULL ? mm_find_channel (session, channel_id) : NULL;
    post = channel != NULL && post_id != NULL ? mm_find_post (channel, post_id, NULL) : NULL;
    if (post == NULL || user_id == NULL || name == NULL || *name == '\0')
        return;

    // What the user asked for since stays on the screen, whatever the server tells of before it.
    asked = g_strcmp0 (user_id, session->me) == 0 ? mm_asked_reaction (session, post_id, name) : NULL;
    if (asked != NULL)
        asked->confirmed = added;
    else
        (void) post_react (post, name, user_id, g_strcmp0 (user_id, session->me) == 0, added);
    // The server changes the time of the post with it: a copy older than the reaction does not
    // take it away again.
    post->update_ms = MAX (post->update_ms, MAX (mm_json_integer (reaction, "create_at"),
                                                 MAX (mm_json_integer (reaction, "update_at"),
                                                      mm_json_integer (reaction, "delete_at"))));
    session->notify (MM_POST, channel, session->notify_data);
}

/* --------------------------------------------------------------------------------------------- */
static gboolean
mm_has_previews (const post_t *post)
{
    for (guint i = 0; post->attachments != NULL && i < post->attachments->len; i++)
        if (((const post_attachment_t *) g_ptr_array_index (post->attachments, i))->preview)
            return TRUE;
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */
/* The previews of @post in place of those of @existing; its other attachments stay. */

static void
mm_take_previews (post_t *existing, post_t *post)
{
    GPtrArray *kept = NULL;

    for (guint i = 0; existing->attachments != NULL && i < existing->attachments->len; i++)
        if (!((const post_attachment_t *) g_ptr_array_index (existing->attachments, i))->preview)
        {
            if (kept == NULL)
                kept = g_ptr_array_new_with_free_func (post_attachment_free);
            g_ptr_array_add (kept, g_ptr_array_steal_index (existing->attachments, i--));
        }
    for (guint i = 0; post->attachments != NULL && i < post->attachments->len; i++)
        if (((const post_attachment_t *) g_ptr_array_index (post->attachments, i))->preview)
        {
            if (kept == NULL)
                kept = g_ptr_array_new_with_free_func (post_attachment_free);
            g_ptr_array_add (kept, g_ptr_array_steal_index (post->attachments, i--));
        }
    g_clear_pointer (&existing->attachments, g_ptr_array_unref);
    existing->attachments = kept;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_merge_post (mm_session_t *session, channel_t *channel, post_t *post, const char *edit_base)
{
    post_t *existing = mm_find_post (channel, post->id,
                                     g_strcmp0 (post->user_id, session->me) == 0
                                     ? post->pending_id : NULL);
    const char *author = g_hash_table_lookup (session->users, post->user_id);

    mm_post_saved (session, post);
    // An older copy has nothing to tell of the reactions asked for.
    if (existing == NULL || post->update_ms >= existing->update_ms)
        mm_take_reactions (session, post);
    if (existing != NULL)
    {
        const gboolean pending = existing->id == NULL;
        const gboolean patch_matches = edit_base != NULL && g_strcmp0 (existing->text, edit_base) == 0;
        // Message edits and unrelated metadata updates have separate timestamps.
        const gboolean newer_text = post->edit_ms > existing->edit_ms
            || (post->edit_ms == existing->edit_ms
                && (post->update_ms > existing->update_ms || patch_matches));

        if (pending)
        {
            existing->id = g_steal_pointer (&post->id);
            mm_set_post_time (channel, existing, post->time_ms);
        }
        if (!existing->deleted && (pending || newer_text))
        {
            g_free (existing->text);
            existing->text = g_steal_pointer (&post->text);
            g_clear_pointer (&existing->attachments, g_ptr_array_unref);
            existing->attachments = g_steal_pointer (&post->attachments);
            existing->bot = post->bot;
            existing->webhook = post->webhook;
            // The name of a webhook may be another one now, or none.
            if (post->named || existing->named)
            {
                g_free (existing->author);
                existing->author = g_strdup (post->named || author == NULL ? post->author : author);
                existing->named = post->named;
            }
            existing->edit_ms = post->edit_ms;
        }
        // The pages of the links may come in a copy that is no newer, of the same text; one of the
        // same time with none does not take them away. A copy of another text has other links.
        else if (!existing->deleted && post->edit_ms == existing->edit_ms
                 && g_strcmp0 (post->text, existing->text) == 0
                 && (post->update_ms > existing->update_ms
                     || (post->update_ms == existing->update_ms && mm_has_previews (post))))
            mm_take_previews (existing, post);
        if (pending || post->update_ms >= existing->update_ms)
        {
            existing->reply_count = post->reply_count;
            // As the server has it now, but for a change of the user's on its way, which stays
            // shown. A copy no newer is of before the change shown.
            if (existing->id != NULL && post->update_ms > existing->update_ms)
            {
                channel->pins_told += existing->pinned != post->pinned;
                if (!mm_pin_or_save_told (session, existing->id, FALSE, post->pinned))
                    existing->pinned = post->pinned;
            }
            else if (pending)
                existing->pinned = post->pinned;
        }
        if (post->files != NULL)
        {
            g_clear_pointer (&existing->files, g_ptr_array_unref);
            existing->files = g_steal_pointer (&post->files);
        }
        // A reaction changes the time of the post: the newer one has them all.
        if (pending || post->update_ms >= existing->update_ms)
        {
            g_autoptr (GHashTable) ids = g_hash_table_new (g_str_hash, g_str_equal);

            g_clear_pointer (&existing->reactions, g_ptr_array_unref);
            existing->reactions = g_steal_pointer (&post->reactions);
            post_quote_free (existing->quote);
            existing->quote = g_steal_pointer (&post->quote);
            mm_name_quote (session, existing->quote, ids);
            mm_queue_users (session, ids);
        }
        existing->update_ms = pending ? post->update_ms : MAX (existing->update_ms, post->update_ms);
        if (post->deleted)
            channel_delete_post (channel, existing);
        existing->delivery = POST_DELIVERED;
        post_free (post);
        return FALSE;
    }

    {
        g_autoptr (GHashTable) ids = g_hash_table_new (g_str_hash, g_str_equal);

        if (author != NULL)
            (void) post_set_author (post, author);
        else
            g_hash_table_add (ids, post->user_id);
        mm_name_quote (session, post->quote, ids);
        mm_queue_users (session, ids);
    }
    mm_insert_post (channel, post);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_visit (mm_session_t *session, const channel_t *channel)
{
    if (channel->team_id == NULL || *channel->team_id == '\0'
        || g_strcmp0 (session->last_team, channel->team_id) == 0)
        return;
    g_free (session->last_team);
    session->last_team = g_strdup (channel->team_id);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_select (mm_session_t *session, channel_t *channel)
{
    session->selected = channel;
    // Another one shown: the one marked not read is seen as any other when it comes again. None
    // shown, as when the window loses the focus, is not another one.
    if (channel != NULL && channel != session->kept_unread)
        session->kept_unread = NULL;
    if (channel == NULL || !mm_available (session))
        return;

    if (channel->loaded)
        mm_view (session, channel);
    else if (!channel->loading)
    {
        g_autofree char *id = mm_url_part (channel->id);
        mm_job_t *job = mm_queue (session, MM_POSTS,
                                  g_strdup_printf ("/channels/%s/posts?page=0&per_page=60", id),
                                  NULL, FALSE);

        job->channel = channel;
        channel->loading = TRUE;
    }
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_older (mm_session_t *session, channel_t *channel)
{
    g_autofree char *id = NULL;
    g_autofree char *before = NULL;
    mm_job_t *job;

    if (channel == NULL || channel != session->selected || channel->loading || !channel->older
        || !mm_available (session))
        return;

    id = mm_url_part (channel->id);
    before = mm_url_part (channel->oldest_id);
    job = mm_queue (session, MM_BEFORE,
                    g_strdup_printf ("/channels/%s/posts?per_page=60&before=%s", id, before),
                    NULL, FALSE);
    job->channel = channel;
    channel->loading = TRUE;
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_thread (mm_session_t *session, channel_t *channel, const char *root_id)
{
    g_autofree char *id = NULL;
    mm_job_t *job;

    if (!session->ready || !mm_available (session))
        return;
    id = mm_url_part (root_id);
    job = mm_queue (session, MM_THREAD, g_strdup_printf ("/posts/%s/thread", id), NULL, FALSE);
    job->channel = channel;
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_owns_post (const mm_session_t *session, const post_t *post)
{
    return session->me != NULL && g_strcmp0 (session->me, post->user_id) == 0;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_edit (mm_session_t *session, channel_t *channel, const char *post_id, const char *message)
{
    g_autofree char *id = NULL;
    post_t *post;
    mm_job_t *job;

    if (channel == NULL || post_id == NULL || !session->ready || !mm_available (session))
        return FALSE;
    post = mm_find_post (channel, post_id, NULL);
    if (post == NULL || post->deleted || post->delivery != POST_DELIVERED
        || !mm_session_owns_post (session, post))
        return FALSE;

    id = mm_url_part (post_id);
    job = mm_queue (session, MM_EDIT, g_strdup_printf ("/posts/%s/patch", id),
                    mm_json_edit_body (message), FALSE);
    job->post_id = g_strdup (post_id);
    job->edit_base = g_strdup (post->text);
    job->channel = channel;
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_react (mm_session_t *session, channel_t *channel, const char *post_id, const char *name,
                  gboolean added)
{
    g_autofree char *post_part = NULL;
    mm_asked_t *asked;
    post_t *post;
    mm_job_t *job;

    if (channel == NULL || post_id == NULL || !session->ready || !mm_available (session))
        return FALSE;
    post = mm_find_post (channel, post_id, NULL);
    if (post == NULL || post->deleted || post->ephemeral || post->delivery != POST_DELIVERED)
        return FALSE;
    // Shown at once; mm_react_done () takes it back if the server does not agree.
    if (!post_react (post, name, session->me, TRUE, added))
        return TRUE;

    asked = mm_asked_reaction (session, post_id, name);
    if (asked == NULL)
    {
        asked = g_new0 (mm_asked_t, 1);
        asked->post_id = g_strdup (post_id);
        asked->name = g_strdup (name);
        asked->confirmed = !added;
        g_hash_table_insert (session->asked, mm_asked_key (post_id, name), asked);
    }
    asked->wanted = added;
    asked->jobs++;

    post_part = mm_url_part (post_id);
    if (added)
        job = mm_queue (session, MM_REACT, g_strdup ("/reactions"),
                        mm_json_reaction_body (session->me, post_id, name), FALSE);
    else
    {
        g_autofree char *me = mm_url_part (session->me);
        g_autofree char *name_part = mm_url_part (name);

        job = mm_queue (session, MM_UNREACT,
                        g_strdup_printf ("/users/%s/posts/%s/reactions/%s", me, post_part, name_part),
                        NULL, FALSE);
    }
    job->post_id = g_strdup (post_id);
    job->reaction = g_strdup (name);
    job->channel = channel;
    session->notify (MM_POST, channel, session->notify_data);
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_asked_free (gpointer data)
{
    mm_asked_t *asked = data;

    g_free (asked->post_id);
    g_free (asked->name);
    g_free (asked);
}

/* --------------------------------------------------------------------------------------------- */
/* A reaction was answered. With no other request for it left the message has what the server has. */
void
mm_react_done (mm_session_t *session, const mm_job_t *job, gboolean ok)
{
    mm_asked_t *asked = mm_asked_reaction (session, job->post_id, job->reaction);
    post_t *post = mm_find_post (job->channel, job->post_id, NULL);
    gboolean refused;

    if (asked == NULL)
        return;
    if (ok)
        asked->confirmed = job->operation == MM_REACT;
    if (--asked->jobs != 0)
        return;
    refused = asked->confirmed != asked->wanted;
    if (post != NULL)
        (void) post_react (post, asked->name, session->me, TRUE, asked->confirmed);
    {
        g_autofree char *key = mm_asked_key (job->post_id, job->reaction);

        g_hash_table_remove (session->asked, key);
    }
    session->notify (MM_POST, job->channel, session->notify_data);
    // Of a message that is gone there is nothing to tell.
    if (refused && post != NULL && !post->deleted && !job->channel->gone)
        session->notify (MM_REACT_FAILED, job->channel, session->notify_data);
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_delete (mm_session_t *session, channel_t *channel, const char *post_id)
{
    g_autofree char *id = NULL;
    const post_t *post;
    mm_job_t *job;

    if (channel == NULL || post_id == NULL || !session->ready || !mm_available (session))
        return FALSE;
    post = mm_find_post (channel, post_id, NULL);
    if (post == NULL || post->deleted || post->delivery != POST_DELIVERED
        || !mm_session_owns_post (session, post))
        return FALSE;

    id = mm_url_part (post_id);
    job = mm_queue (session, MM_DELETE, g_strdup_printf ("/posts/%s", id), NULL, FALSE);
    job->post_id = g_strdup (post_id);
    job->channel = channel;
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_download (mm_session_t *session, const char *file_id, const char *path)
{
    mm_file_job_t *job;

    if (!session->ready || !mm_available (session))
        return FALSE;
    // Asked for again, it is still one file.
    if (session->file_active != NULL && g_strcmp0 (session->file_active->path, path) == 0)
        return TRUE;
    for (GList *l = session->file_queue.head; l != NULL; l = g_list_next (l))
        if (g_strcmp0 (((const mm_file_job_t *) l->data)->path, path) == 0)
            return TRUE;
    job = g_new0 (mm_file_job_t, 1);
    job->file_id = g_strdup (file_id);
    job->path = g_strdup (path);
    g_queue_push_tail (&session->file_queue, job);
    mm_start_file (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
const char *
mm_session_downloaded (const mm_session_t *session)
{
    return session->downloaded;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_send (mm_session_t *session, channel_t *channel, const char *message,
                 const char *root_id)
{
    return mm_session_send_files (session, channel, message, root_id, NULL);
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_send_files (mm_session_t *session, channel_t *channel, const char *message,
                       const char *root_id, const GPtrArray *files)
{
    g_autofree char *pending_id = NULL;
    post_t *post;
    const char *author;
    mm_job_t *job;

    if (channel == NULL || !session->ready || !mm_available (session))
        return FALSE;
    mm_typed (session);

    pending_id = g_uuid_string_random ();
    author = g_hash_table_lookup (session->users, session->me);
    post = post_new (g_get_real_time () / 1000, author, message);
    post->user_id = g_strdup (session->me);
    post->pending_id = g_strdup (pending_id);
    post->root_id = g_strdup (root_id);
    post->delivery = POST_PENDING;
    channel->last_post_ms = MAX (channel->last_post_ms, post->time_ms);
    if (files != NULL && files->len != 0)
    {
        mm_file_job_t *file_job = g_new0 (mm_file_job_t, 1);
        mm_upload_t *upload = g_new0 (mm_upload_t, 1);

        upload->channel = channel;
        upload->post = post;
        upload->files = g_ptr_array_new_with_free_func (post_file_free);
        upload->ids = g_ptr_array_new_with_free_func (g_free);
        post->files = g_ptr_array_new_with_free_func (post_file_free);
        for (guint i = 0; i < files->len; i++)
        {
            const post_file_t *file = g_ptr_array_index ((GPtrArray *) files, i);
            post_file_t *copy = post_file_new (NULL, file->name, file->size);

            copy->data = g_bytes_ref (file->data);
            g_ptr_array_add (upload->files, copy);
            g_ptr_array_add (post->files, post_file_new (NULL, file->name, file->size));
        }
        file_job->upload = upload;
        g_queue_push_tail (&session->file_queue, file_job);
    }
    else
    {
        job = mm_queue (session, MM_SEND, g_strdup ("/posts"),
                        mm_json_post_body (channel->id, message, pending_id, root_id, NULL), FALSE);
        job->pending = post;
        job->channel = channel;
    }
    g_ptr_array_add (channel->posts, post);
    mm_start_file (session);
    session->notify (MM_POST, channel, session->notify_data);
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_locate (mm_session_t *session, const char *post_id)
{
    g_autofree char *part = mm_url_part (post_id);
    mm_job_t *job;

    if (!session->ready || session->stopped)
    {
        for (guint i = 0; i < G_N_ELEMENTS (session->located); i++)
            g_clear_pointer (&session->located[i], g_free);
        session->located[1] = g_strdup (post_id);
        session->notify (MM_LOCATED, NULL, session->notify_data);
        return;
    }
    job = mm_queue (session, MM_LOCATE, g_strdup_printf ("/posts/%s", part), NULL, TRUE);
    job->post_id = g_strdup (post_id);
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
const char *
mm_session_located (const mm_session_t *session, const char **post_id, const char **root_id)
{
    *post_id = session->located[1];
    *root_id = session->located[2];
    return session->located[0];
}

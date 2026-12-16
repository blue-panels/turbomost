/* turbomost: the Mattermost session: messages the server sends later. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/mm/private.h"

/* --------------------------------------------------------------------------------------------- */

static gint
mm_scheduled_order (gconstpointer a, gconstpointer b)
{
    const scheduled_t *one = *(const scheduled_t *const *) a;
    const scheduled_t *other = *(const scheduled_t *const *) b;

    return one->at_ms < other->at_ms ? -1 : one->at_ms > other->at_ms ? 1 : g_strcmp0 (one->id, other->id);
}

/* --------------------------------------------------------------------------------------------- */

static scheduled_t *
mm_scheduled_from_json (JsonObject *object)
{
    const char *id = object != NULL ? mm_json_string (object, "id") : NULL;
    const char *channel = object != NULL ? mm_json_string (object, "channel_id") : NULL;
    const char *root = object != NULL ? mm_json_string (object, "root_id") : NULL;
    const char *message = object != NULL ? mm_json_string (object, "message") : NULL;
    const char *error = object != NULL ? mm_json_string (object, "error_code") : NULL;
    JsonArray *files = object != NULL ? mm_json_array (object, "file_ids") : NULL;
    scheduled_t *s;

    if (id == NULL || *id == '\0' || channel == NULL || *channel == '\0')
        return NULL;
    s = scheduled_new ();
    s->id = g_strdup (id);
    s->channel_id = g_strdup (channel);
    s->root_id = root != NULL && *root != '\0' ? g_strdup (root) : NULL;
    s->message = g_strdup (message != NULL ? message : "");
    s->at_ms = mm_json_integer (object, "scheduled_at");
    s->update_ms = mm_json_integer (object, "update_at");
    s->error = error != NULL && *error != '\0' ? g_strdup (error) : NULL;
    for (guint i = 0; files != NULL && i < json_array_get_length (files); i++)
    {
        JsonNode *node = json_array_get_element (files, i);

        if (json_node_get_value_type (node) != G_TYPE_STRING)
            continue;
        if (s->file_ids == NULL)
            s->file_ids = g_ptr_array_new_with_free_func (g_free);
        g_ptr_array_add (s->file_ids, g_strdup (json_node_get_string (node)));
    }
    return s;
}

/* --------------------------------------------------------------------------------------------- */

static scheduled_t *
mm_scheduled_find (const mm_session_t *session, const char *id, guint *index)
{
    for (guint i = 0; session->scheduled != NULL && i < session->scheduled->len; i++)
    {
        scheduled_t *s = g_ptr_array_index (session->scheduled, i);

        if (g_strcmp0 (s->id, id) == 0)
        {
            if (index != NULL)
                *index = i;
            return s;
        }
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* In place of the copy it has, unless that one is newer; @s is taken */
static void
mm_scheduled_put (mm_session_t *session, scheduled_t *s)
{
    guint index;
    const scheduled_t *old;

    if (session->scheduled == NULL)
        session->scheduled = g_ptr_array_new_with_free_func (scheduled_free);
    old = mm_scheduled_find (session, s->id, &index);
    if (old != NULL && old->update_ms > s->update_ms)
    {
        scheduled_free (s);
        return;
    }
    // One being sent now stays so, whatever copy comes meanwhile.
    if (old != NULL)
    {
        s->sending |= old->sending;
        g_ptr_array_remove_index (session->scheduled, index);
    }
    g_ptr_array_add (session->scheduled, s);
    g_ptr_array_sort (session->scheduled, mm_scheduled_order);
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
mm_scheduled_drop (mm_session_t *session, const char *id)
{
    guint index;

    if (mm_scheduled_find (session, id, &index) == NULL)
        return FALSE;
    g_ptr_array_remove_index (session->scheduled, index);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

char *
mm_scheduled_body (const char *id, const char *channel_id, const char *root_id, const char *message,
                   const GPtrArray *file_ids, gint64 at_ms)
{
    JsonObject *object = json_object_new ();
    JsonNode *root = json_node_new (JSON_NODE_OBJECT);
    g_autoptr (JsonGenerator) generator = json_generator_new ();

    if (id != NULL)
        json_object_set_string_member (object, "id", id);
    json_object_set_string_member (object, "channel_id", channel_id);
    json_object_set_string_member (object, "root_id", root_id != NULL ? root_id : "");
    json_object_set_string_member (object, "message", message);
    json_object_set_int_member (object, "scheduled_at", at_ms);
    if (file_ids != NULL)
    {
        JsonArray *ids = json_array_new ();

        for (guint i = 0; i < file_ids->len; i++)
            json_array_add_string_element (ids, g_ptr_array_index ((GPtrArray *) file_ids, i));
        json_object_set_array_member (object, "file_ids", ids);
    }
    json_node_take_object (root, object);
    json_generator_set_root (generator, root);
    json_node_unref (root);
    return json_generator_to_data (generator, NULL);
}

/* --------------------------------------------------------------------------------------------- */
/* The server tells whether it has them in its settings for the clients: with no license the key is
   not there. */

void
mm_scheduled_config (mm_session_t *session, JsonObject *config)
{
    session->scheduled_on = g_strcmp0 (mm_json_string (config, "ScheduledPosts"), "true") == 0;
    mm_scheduled_load (session);
}

/* --------------------------------------------------------------------------------------------- */
/* Those of every team; the conversations with people come with the first. */

void
mm_scheduled_load (mm_session_t *session)
{
    GHashTableIter iter;
    gpointer team;
    gboolean first = TRUE;

    if (!session->scheduled_on)
        return;
    // Not now, as after an answer that tells to wait: asked for when the next request goes.
    if (!session->ready || !mm_available (session))
    {
        session->scheduled_stale = TRUE;
        return;
    }
    session->scheduled_stale = FALSE;
    session->scheduled_asked++;
    session->scheduled_left = g_hash_table_size (session->teams);
    session->scheduled_partial = FALSE;
    g_hash_table_remove_all (session->scheduled_gone);
    g_hash_table_remove_all (session->scheduled_seen);
    g_hash_table_iter_init (&iter, session->teams);
    while (g_hash_table_iter_next (&iter, &team, NULL))
    {
        g_autofree char *part = mm_url_part (team);
        mm_job_t *job = mm_queue (session, MM_SCHEDULED,
                                  g_strdup_printf ("/posts/scheduled/team/%s%s", part,
                                                   first ? "?includeDirectChannels=true" : ""),
                                  NULL, FALSE);

        job->team_id = g_strdup (team);
        job->search = session->scheduled_asked;
        first = FALSE;
    }
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
/* One array for the team, one for the conversations with people */

gboolean
mm_scheduled_list (mm_session_t *session, const mm_job_t *job, JsonObject *object)
{
    g_autoptr (GList) members = json_object_get_members (object);

    if (job->search != session->scheduled_asked)
        return TRUE;
    for (GList *l = members; l != NULL; l = l->next)
    {
        JsonArray *array = mm_json_array (object, l->data);

        for (guint i = 0; array != NULL && i < json_array_get_length (array); i++)
        {
            JsonNode *node = json_array_get_element (array, i);
            scheduled_t *s =
                mm_scheduled_from_json (JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL);

            if (s == NULL)
                continue;
            if (g_hash_table_contains (session->scheduled_gone, s->id))
            {
                scheduled_free (s);
                continue;
            }
            g_hash_table_add (session->scheduled_seen, g_strdup (s->id));
            mm_scheduled_put (session, s);
        }
    }
    if (session->scheduled_left > 0)
        session->scheduled_left--;
    if (session->scheduled_left == 0)
    {
        // Those the answers do not have were sent or taken away meanwhile; with an answer that did
        // not come, they may be of its team and are kept.
        if (session->scheduled == NULL)
            session->scheduled = g_ptr_array_new_with_free_func (scheduled_free);
        for (guint i = session->scheduled->len; i > 0 && !session->scheduled_partial; i--)
        {
            const scheduled_t *s = g_ptr_array_index (session->scheduled, i - 1);

            if (!g_hash_table_contains (session->scheduled_seen, s->id))
                g_ptr_array_remove_index (session->scheduled, i - 1);
        }
        session->notify (MM_SCHEDULED_CHANGED, NULL, session->notify_data);
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
mm_scheduled_done (mm_session_t *session, const mm_job_t *job, JsonObject *object)
{
    scheduled_t *s;

    // Gone, as an answer to an edit before it may have put it back
    if (job->operation == MM_UNSCHEDULE)
    {
        if (mm_scheduled_drop (session, job->channel_id))
            session->notify (MM_SCHEDULED_CHANGED, NULL, session->notify_data);
        return TRUE;
    }
    s = mm_scheduled_from_json (object);
    if (s == NULL)
        return FALSE;
    if (g_hash_table_contains (session->scheduled_gone, s->id))
    {
        scheduled_free (s);
        return TRUE;
    }
    mm_scheduled_put (session, s);
    session->notify (MM_SCHEDULED_CHANGED, NULL, session->notify_data);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
/* The text not put off goes back to the one who wrote it; the list as the server has it comes
   again. */

void
mm_scheduled_failed (mm_session_t *session, const mm_job_t *job)
{
    // Sent now, and the server did not take the one put off away: it would be sent again.
    if (job->operation == MM_UNSCHEDULE && job->scheduled_id != NULL)
    {
        session->notify (MM_SCHEDULE_KEPT, job->channel, session->notify_data);
        if (!session->stopped)
            mm_scheduled_load (session);
        return;
    }
    // Sent now and refused: it stays put off, and may be sent again.
    if (job->scheduled_id != NULL)
    {
        scheduled_t *s = mm_scheduled_find (session, job->scheduled_id, NULL);

        if (s != NULL)
            s->sending = FALSE;
        session->notify (MM_SCHEDULED_CHANGED, NULL, session->notify_data);
        return;
    }
    if (job->operation == MM_SCHEDULE || job->operation == MM_RESCHEDULE)
    {
        session->refused = (mm_refused_t) { job->notice, job->post_id, FALSE, job->files };
        session->notify (MM_SCHEDULE_FAILED, job->channel, session->notify_data);
        session->refused = (mm_refused_t) { 0 };
    }
    if (job->operation != MM_SCHEDULE && !session->stopped)
        mm_scheduled_load (session);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
mm_ws_scheduled (mm_session_t *session, const char *event, JsonObject *data)
{
    const gboolean created = strcmp (event, "scheduled_post_created") == 0;
    const gboolean updated = strcmp (event, "scheduled_post_updated") == 0;
    const gboolean deleted = strcmp (event, "scheduled_post_deleted") == 0;
    const char *text = mm_json_string (data, "scheduledPost");
    g_autoptr (JsonParser) parser = NULL;
    JsonNode *root;
    scheduled_t *s;

    if (!created && !updated && !deleted)
        return FALSE;
    if (text == NULL)
        return TRUE;
    parser = json_parser_new ();
    if (!json_parser_load_from_data (parser, text, -1, NULL))
        return TRUE;
    root = json_parser_get_root (parser);
    s = mm_scheduled_from_json (root != NULL && JSON_NODE_HOLDS_OBJECT (root) ? json_node_get_object (root) : NULL);
    if (s == NULL)
        return TRUE;
    // During a refresh, an event is newer than the answers on their way: one made is not taken as
    // gone for not being in them, one taken away does not come back with them.
    if (session->scheduled_left > 0)
        g_hash_table_add (deleted ? session->scheduled_gone : session->scheduled_seen, g_strdup (s->id));
    if (deleted)
    {
        (void) mm_scheduled_drop (session, s->id);
        scheduled_free (s);
    }
    else
        mm_scheduled_put (session, s);
    session->notify (MM_SCHEDULED_CHANGED, NULL, session->notify_data);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
/*** public functions ****************************************************************************/
/* --------------------------------------------------------------------------------------------- */

gboolean
mm_session_schedules (const mm_session_t *session)
{
    return session->scheduled_on;
}

/* --------------------------------------------------------------------------------------------- */

const GPtrArray *
mm_session_scheduled (const mm_session_t *session)
{
    return session->scheduled;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
mm_session_schedule (mm_session_t *session, channel_t *channel, const char *message, const char *root_id,
                     const GPtrArray *files, gint64 at_ms)
{
    mm_job_t *job;

    if (!session->scheduled_on || channel == NULL || channel->id == NULL || !session->ready
        || !mm_available (session))
        return FALSE;
    // The files go first, as for a message sent now; the message is put off after them.
    if (files != NULL && files->len != 0)
    {
        mm_file_job_t *file_job = g_new0 (mm_file_job_t, 1);
        mm_upload_t *upload = g_new0 (mm_upload_t, 1);
        post_t *post = post_new (g_get_real_time () / 1000, NULL, message);

        post->root_id = g_strdup (root_id);
        upload->channel = channel;
        upload->post = post;
        upload->schedule_at = at_ms;
        upload->files = g_ptr_array_new_with_free_func (post_file_free);
        upload->ids = g_ptr_array_new_with_free_func (g_free);
        for (guint i = 0; i < files->len; i++)
        {
            const post_file_t *file = g_ptr_array_index ((GPtrArray *) files, i);
            post_file_t *copy = post_file_new (NULL, file->name, file->size);

            copy->data = g_bytes_ref (file->data);
            g_ptr_array_add (upload->files, copy);
        }
        file_job->upload = upload;
        g_queue_push_tail (&session->file_queue, file_job);
        mm_start_file (session);
        return TRUE;
    }
    job = mm_queue (session, MM_SCHEDULE, g_strdup ("/posts/schedule"),
                    mm_scheduled_body (NULL, channel->id, root_id, message, NULL, at_ms), FALSE);
    job->channel = channel;
    job->notice = g_strdup (message);
    job->post_id = g_strdup (root_id);
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
mm_session_reschedule (mm_session_t *session, const char *id, const char *message, gint64 at_ms)
{
    scheduled_t *s = mm_scheduled_find (session, id, NULL);
    g_autofree char *part = NULL;
    mm_job_t *job;

    if (s == NULL || s->sending || !session->ready || !mm_available (session))
        return FALSE;
    part = mm_url_part (s->id);
    job = mm_queue (session, MM_RESCHEDULE, g_strdup_printf ("/posts/schedule/%s", part),
                    mm_scheduled_body (s->id, s->channel_id, s->root_id, message, s->file_ids, at_ms), FALSE);
    job->channel = mm_find_channel (session, s->channel_id);
    job->notice = g_strdup (message);
    job->post_id = g_strdup (s->root_id);
    // Shown at once; the answer, or the list after a refusal, tells how it is. The text may be the
    // one it has.
    {
        char *text = g_strdup (message);

        g_free (s->message);
        s->message = text;
    }
    s->at_ms = at_ms;
    g_clear_pointer (&s->error, g_free);
    g_ptr_array_sort (session->scheduled, mm_scheduled_order);
    session->notify (MM_SCHEDULED_CHANGED, NULL, session->notify_data);
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

/* After it was sent now, @sent: a refusal is told of, the message would go twice. */
static gboolean
mm_scheduled_take_away (mm_session_t *session, const char *id, gboolean sent)
{
    g_autofree char *part = NULL;
    mm_job_t *job;

    // After it was sent now it is asked for anyway, to go once the server may be asked.
    if (mm_scheduled_find (session, id, NULL) == NULL || !session->ready || (!sent && !mm_available (session)))
        return FALSE;
    part = mm_url_part (id);
    // Gone: neither a list nor the answer to an edit on its way brings it back.
    g_hash_table_add (session->scheduled_gone, g_strdup (id));
    job = mm_queue (session, MM_UNSCHEDULE, g_strdup_printf ("/posts/schedule/%s", part), NULL, FALSE);
    job->channel_id = g_strdup (id);  // of the one put off, not of a channel
    if (sent)
        job->scheduled_id = g_strdup (id);
    (void) mm_scheduled_drop (session, id);
    session->notify (MM_SCHEDULED_CHANGED, NULL, session->notify_data);
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
mm_session_unschedule (mm_session_t *session, const char *id)
{
    return mm_scheduled_take_away (session, id, FALSE);
}

/* --------------------------------------------------------------------------------------------- */

void
mm_scheduled_sent (mm_session_t *session, const char *id)
{
    (void) mm_scheduled_take_away (session, id, TRUE);
}

/* --------------------------------------------------------------------------------------------- */
/* As a message written now, with the files it has on the server; then the server forgets it. */

gboolean
mm_session_send_scheduled (mm_session_t *session, const char *id)
{
    const scheduled_t *s = mm_scheduled_find (session, id, NULL);
    channel_t *channel = s != NULL ? mm_find_channel (session, s->channel_id) : NULL;
    g_autofree char *pending_id = NULL;
    const char *author;
    post_t *post;
    mm_job_t *job;

    // Once: a second one would be a second message.
    if (channel == NULL || s->sending || !session->ready || !mm_available (session))
        return FALSE;
    ((scheduled_t *) s)->sending = TRUE;
    pending_id = g_uuid_string_random ();
    author = g_hash_table_lookup (session->users, session->me);
    post = post_new (g_get_real_time () / 1000, author, s->message);
    post->user_id = g_strdup (session->me);
    post->pending_id = g_strdup (pending_id);
    post->root_id = g_strdup (s->root_id);
    post->delivery = POST_PENDING;
    job = mm_queue (session, MM_SEND, g_strdup ("/posts"),
                    mm_json_post_body (channel->id, s->message, pending_id, s->root_id, s->file_ids), FALSE);
    job->pending = post;
    job->channel = channel;
    // Taken away once it is sent, and not if it is not
    job->scheduled_id = g_strdup (id);
    g_ptr_array_add (channel->posts, post);
    channel->last_post_ms = MAX (channel->last_post_ms, post->time_ms);
    session->notify (MM_POST, channel, session->notify_data);
    mm_start_next (session);
    return TRUE;
}

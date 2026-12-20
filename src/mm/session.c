/* turbomost: the Mattermost session: its queue of requests and its answers. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/mm/private.h"

/* --------------------------------------------------------------------------------------------- */
static const char *
mm_job_method (const mm_job_t *job)
{
    return job->operation == MM_EDIT || job->operation == MM_SET_STATUS || job->operation == MM_THREAD_READ || job->operation == MM_FOLLOW
            || job->operation == MM_RESCHEDULE || job->operation == MM_HEADER || job->operation == MM_SAVE ? "PUT" : job->operation == MM_DELETE || job->operation == MM_LEAVE
            || job->operation == MM_UNREACT || job->operation == MM_UNFOLLOW || job->operation == MM_UNSCHEDULE
        ? "DELETE"
        : job->body != NULL ? "POST" : "GET";
}

/* --------------------------------------------------------------------------------------------- */
/* Repeating a write could duplicate a message, overwrite a newer edit or mark unseen posts read. */

static gboolean
mm_job_is_read (const mm_job_t *job)
{
    return job->operation != MM_SEND && job->operation != MM_EDIT && job->operation != MM_DELETE
        && job->operation != MM_REACT && job->operation != MM_UNREACT
        && job->operation != MM_THREAD_READ && job->operation != MM_THREAD_UNREAD
        && job->operation != MM_FOLLOW && job->operation != MM_COMMAND
        && job->operation != MM_SET_STATUS && job->operation != MM_UNREAD
        && job->operation != MM_SCHEDULE && job->operation != MM_RESCHEDULE && job->operation != MM_UNSCHEDULE
        && job->operation != MM_SCHEDULED  // it holds nothing up
        && job->operation != MM_COMMANDS && job->operation != MM_STATUSES  // these hold nothing up
        && job->operation != MM_EMOJI
        && job->operation != MM_OUTSIDERS
        && job->operation != MM_UNFOLLOW && job->operation != MM_VIEW && job->operation != MM_JOIN && job->operation != MM_CREATE
        && job->operation != MM_DIRECT && job->operation != MM_LEAVE && job->operation != MM_HEADER
        && job->operation != MM_PIN && job->operation != MM_UNPIN && job->operation != MM_SAVE
        && job->operation != MM_UNSAVE;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_job_is_find (const mm_job_t *job)
{
    return job->operation == MM_FIND_CHANNELS || job->operation == MM_FIND_PEOPLE;
}

/* --------------------------------------------------------------------------------------------- */
static gboolean
mm_job_is_of_channel (const mm_job_t *job)
{
    return job->operation == MM_JOIN || job->operation == MM_CREATE || job->operation == MM_DIRECT
        || job->operation == MM_LEAVE || job->operation == MM_PERSON || job->operation == MM_CHANNEL_NAME;
}

/* --------------------------------------------------------------------------------------------- */
static gboolean
mm_job_is_of_threads (const mm_job_t *job)
{
    return job->operation == MM_CONFIG || job->operation == MM_THREADS || job->operation == MM_THREAD_READ
        || job->operation == MM_THREAD_UNREAD || job->operation == MM_FOLLOW || job->operation == MM_UNFOLLOW;
}

/* --------------------------------------------------------------------------------------------- */
static gboolean
mm_job_is_pin_or_save (const mm_job_t *job)
{
    return job->operation == MM_PIN || job->operation == MM_UNPIN || job->operation == MM_SAVE
        || job->operation == MM_UNSAVE;
}

/* --------------------------------------------------------------------------------------------- */
/* A server may forbid this and allow the rest. */

static gboolean
mm_job_may_be_denied (const mm_job_t *job)
{
    return job->operation == MM_SEND || job->operation == MM_EDIT || job->operation == MM_DELETE
        || job->operation == MM_REACT || job->operation == MM_UNREACT
        || job->operation == MM_SEARCH || job->operation == MM_GROUPS || job->operation == MM_MENTION_ME
        || job->operation == MM_MEMBER
        || job->operation == MM_CHANNEL
        || job->operation == MM_STATUSES || job->operation == MM_SET_STATUS || job->operation == MM_USERS
        || job->operation == MM_UNREAD
        || job->operation == MM_LOCATE || job->operation == MM_COMMANDS || job->operation == MM_COMMAND
        || job->operation == MM_OUTSIDERS
        || job->operation == MM_SCHEDULED || job->operation == MM_SCHEDULE || job->operation == MM_RESCHEDULE
        || job->operation == MM_UNSCHEDULE || job->operation == MM_HEADER
        || job->operation == MM_SAVED_IDS || job->operation == MM_EMOJI || mm_job_is_pin_or_save (job)
        || mm_job_is_of_threads (job)
        || job->operation == MM_CHANNEL_USERS || mm_job_is_find (job) || mm_job_is_of_channel (job)
        || (job->channel != NULL && job->channel->gone);
}

/* --------------------------------------------------------------------------------------------- */
static void
mm_trace (mm_session_t *session, const mm_job_t *job, const char *result)
{
    g_autofree char *line = g_strdup_printf ("%s /api/v4%s%s%s", mm_job_method (job), job->path,
                                              result != NULL ? "  ->  " : "",
                                              result != NULL ? result : "");

    if (session->trace->len == 100)
        g_ptr_array_remove_index (session->trace, 0);
    g_ptr_array_add (session->trace, post_new (g_get_real_time () / 1000, "HTTP", line));
    session->notify (MM_TRACE, NULL, session->notify_data);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_status (mm_session_t *session, const char *status)
{
    session->status = status;
    session->notify (MM_STATUS, NULL, session->notify_data);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_job_free (mm_job_t *job)
{
    g_free (job->path);
    g_free (job->body);
    g_free (job->team_id);
    g_free (job->post_id);
    g_free (job->reaction);
    g_free (job->scheduled_id);
    g_clear_pointer (&job->files, g_ptr_array_unref);
    g_free (job->channel_id);
    g_free (job->notice);
    g_free (job->edit_base);
    g_free (job->team);
    g_free (job->mention);
    g_clear_pointer (&job->people, g_ptr_array_unref);
    g_free (job);
}

/* --------------------------------------------------------------------------------------------- */
mm_job_t *
mm_queue (mm_session_t *session, mm_operation_t operation, char *path, char *body, gboolean first)
{
    mm_job_t *job = g_new0 (mm_job_t, 1);

    job->operation = operation;
    job->path = path;
    job->body = body;
    job->epoch = session->ws_epoch;
    if (first)
        g_queue_push_head (&session->queue, job);
    else
        g_queue_push_tail (&session->queue, job);
    return job;
}

/* --------------------------------------------------------------------------------------------- */
char *
mm_url_part (const char *value)
{
    return g_uri_escape_string (value, NULL, FALSE);
}

/* --------------------------------------------------------------------------------------------- */
channel_t *
mm_find_channel (const mm_session_t *session, const char *id)
{
    guint i;

    for (i = 0; i < session->channels->len; i++)
    {
        channel_t *channel = g_ptr_array_index (session->channels, i);

        if (strcmp (channel->id, id) == 0)
            return channel;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */
static void
mm_job_failed (mm_session_t *session, mm_job_t *job)
{
    if (job->operation == MM_SEARCH && job->search == session->search)
    {
        session->search_left--;
        session->search_failed++;
        session->notify (MM_FOUND, NULL, session->notify_data);
    }
    // The words of before, if the user cannot be had again: those set meanwhile are not looked for.
    if (job->operation == MM_MENTION_ME && job->search == session->search)
    {
        session->search_failed++;
        mm_mentions_groups (session);
    }
    // No groups, as with no license: the mentions are looked for all the same. Another failure
    // leaves out the mentions of the groups: what is found is not all.
    if (job->operation == MM_GROUPS && job->search == session->search)
    {
        if (!job->denied)
            session->search_failed++;
        mm_mentions_search (session, NULL);
    }
    if (mm_job_is_find (job) && job->search == session->find)
    {
        session->find_left--;
        session->notify (MM_CHOICES, NULL, session->notify_data);
    }
    if (mm_job_is_of_channel (job) || job->open)
        session->notify (MM_CHANNEL_FAILED, NULL, session->notify_data);
    if (job->operation == MM_POSTS || job->operation == MM_BEFORE)
        job->channel->loading = FALSE;
    if (job->operation == MM_CHANNEL_USERS)
        session->notify (MM_PEOPLE, job->channel, session->notify_data);
    if (job->operation == MM_LOCATE)
    {
        for (guint i = 0; i < G_N_ELEMENTS (session->located); i++)
            g_clear_pointer (&session->located[i], g_free);
        // Which message was not found
        session->located[1] = g_strdup (job->post_id);
        session->notify (MM_LOCATED, NULL, session->notify_data);
    }
    if (job->operation == MM_COMMANDS)
        mm_commands_failed (session, job);
    if (job->operation == MM_SCHEDULE || job->operation == MM_RESCHEDULE || job->operation == MM_UNSCHEDULE
        || job->scheduled_id != NULL)
        mm_scheduled_failed (session, job);
    // A list that will not come is not waited for.
    if (job->operation == MM_SCHEDULED && job->search == session->scheduled_asked && session->scheduled_left > 0)
    {
        session->scheduled_partial = TRUE;
        // Those of the other teams came: they are shown.
        if (--session->scheduled_left == 0)
            session->notify (MM_SCHEDULED_CHANGED, NULL, session->notify_data);
    }
    // None, not asked for again with this word
    if (job->operation == MM_OUTSIDERS && session->outsiders_of != NULL
        && g_strcmp0 (job->notice, session->outsiders_of) == 0)
    {
        session->outsiders = g_ptr_array_new_with_free_func (member_free);
        session->notify (MM_OUTSIDERS_CAME, NULL, session->notify_data);
    }
    if (mm_job_is_pin_or_save (job))
        mm_pin_or_save_failed (session, job);
    if (job->operation == MM_EMOJI)
        mm_emoji_done (session, FALSE);
    // Not marked: the thread open is read again, unless it was marked once more since.
    if (job->operation == MM_THREAD_UNREAD && job->page == session->thread_unread_asked
        && g_strcmp0 (session->thread_kept_unread, job->post_id) == 0)
        g_clear_pointer (&session->thread_kept_unread, g_free);
    // Not marked: the channel shown is read again.
    if (job->operation == MM_UNREAD && session->kept_unread == job->channel)
    {
        session->kept_unread = NULL;
        if (session->selected == job->channel && !session->stopped)
            mm_view (session, job->channel);
        session->notify (MM_CHANNELS, NULL, session->notify_data);
    }
    if (job->operation == MM_COMMAND)
        mm_command_failed (session, job, job->unknown);
    if (job->operation == MM_REACT || job->operation == MM_UNREACT)
        mm_react_done (session, job, FALSE);
    // What was shown as done is not: the server tells how it is.
    if ((job->operation == MM_THREAD_READ || job->operation == MM_THREAD_UNREAD
         || job->operation == MM_UNFOLLOW) && !session->stopped)
        mm_session_load_threads (session);
    if (job->operation == MM_EDIT)
        session->notify (MM_EDIT_FAILED, job->channel, session->notify_data);
    if (job->pending != NULL && job->pending->delivery != POST_DELIVERED)
    {
        job->pending->delivery = POST_FAILED;
        session->notify (MM_POST, job->channel, session->notify_data);
    }
}

/* --------------------------------------------------------------------------------------------- */
static void
mm_file_job_free (mm_file_job_t *job)
{
    if (job->upload != NULL)
    {
        g_ptr_array_unref (job->upload->files);
        g_ptr_array_unref (job->upload->ids);
        g_free (job->upload);
    }
    g_free (job->file_id);
    g_free (job->path);
    g_free (job);
}

/* --------------------------------------------------------------------------------------------- */
static void
mm_file_job_failed (mm_session_t *session, mm_file_job_t *job)
{
    if (job->upload != NULL && job->upload->schedule_at != 0)
    {
        // Its text goes back to the one who wrote it.
        session->refused = (mm_refused_t) { job->upload->post->text, job->upload->post->root_id, FALSE,
                                            job->upload->files };
        session->notify (MM_SCHEDULE_FAILED, job->upload->channel, session->notify_data);
        session->refused = (mm_refused_t) { 0 };
        post_free (job->upload->post);
    }
    else if (job->upload != NULL)
    {
        job->upload->post->delivery = POST_FAILED;
        session->notify (MM_POST, job->upload->channel, session->notify_data);
    }
    mm_file_job_free (job);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_clear_queue (mm_session_t *session)
{
    mm_file_job_t *file;
    mm_job_t *job;

    while ((file = g_queue_pop_head (&session->file_queue)) != NULL)
        mm_file_job_failed (session, file);

    while ((job = g_queue_pop_head (&session->queue)) != NULL)
    {
        mm_job_failed (session, job);
        mm_job_free (job);
    }
}

/* --------------------------------------------------------------------------------------------- */
static gint64
mm_retry_after (const mm_session_t *session, const http_response_t *response)
{
    guint i;

    for (i = 0; i < response->headers->len; i++)
    {
        const http_header_t *header = g_ptr_array_index (response->headers, i);
        guint64 seconds;
        time_t date;

        if (g_ascii_strcasecmp (header->name, "Retry-After") != 0)
            continue;

        if (g_ascii_string_to_unsigned (header->value, 10, 0, G_MAXINT64 / G_USEC_PER_SEC / 2,
                                        &seconds, NULL))
            return MAX (1, (gint64) seconds);

        date = session->curl->curl_getdate (header->value, NULL);
        if (date != (time_t) -1)
            return CLAMP ((gint64) date - g_get_real_time () / G_USEC_PER_SEC, 1,
                          G_MAXINT64 / G_USEC_PER_SEC / 2);
    }
    return 60;
}

/* --------------------------------------------------------------------------------------------- */
static void
mm_file_done (mm_session_t *session, const http_response_t *response)
{
    mm_file_job_t *job = g_steal_pointer (&session->file_active);
    mm_upload_t *upload = job->upload;
    const gboolean complete = response->state == HTTP_STATE_COMPLETE && response->status >= 200
        && response->status < 300;
    gboolean ok = FALSE;

    if (upload != NULL)
    {
        g_autoptr (JsonParser) parser = complete ? mm_json_response (response, NULL) : NULL;
        JsonNode *root = parser != NULL ? json_parser_get_root (parser) : NULL;
        char *id = root != NULL && JSON_NODE_HOLDS_OBJECT (root)
            ? mm_json_uploaded_id (json_node_get_object (root)) : NULL;

        ok = id != NULL;
        if (ok)
            g_ptr_array_add (upload->ids, id);
        if (ok && upload->ids->len < upload->files->len)
            g_queue_push_head (&session->file_queue, g_steal_pointer (&job));
        else if (ok && upload->schedule_at != 0)
        {
            post_t *post = upload->post;
            mm_job_t *schedule = mm_queue (session, MM_SCHEDULE, g_strdup ("/posts/schedule"),
                                           mm_scheduled_body (NULL, upload->channel->id, post->root_id,
                                                              post->text, upload->ids, upload->schedule_at),
                                           FALSE);

            schedule->channel = upload->channel;
            schedule->files = g_ptr_array_ref (upload->files);
            schedule->notice = g_strdup (post->text);
            schedule->post_id = g_strdup (post->root_id);
            post_free (g_steal_pointer (&upload->post));
        }
        else if (ok)
        {
            const post_t *post = upload->post;
            mm_job_t *send = mm_queue (session, MM_SEND, g_strdup ("/posts"),
                                       mm_json_post_body (upload->channel->id, post->text,
                                                          post->pending_id, post->root_id,
                                                          upload->ids), FALSE);

            send->pending = upload->post;
            send->channel = upload->channel;
        }
    }
    else if (complete && http_body_save (response->body, job->path, FALSE, NULL))
    {
        ok = TRUE;
        g_free (session->downloaded);
        session->downloaded = g_strdup (job->path);
        session->notify (MM_FILE, NULL, session->notify_data);
    }

    if (!ok)
    {
        if (response->status == 429)
            session->retry_at = g_get_monotonic_time ()
                + mm_retry_after (session, response) * G_USEC_PER_SEC;
        mm_file_job_failed (session, g_steal_pointer (&job));
        mm_status (session, upload != NULL ? "File upload failed." : "File download failed.");
    }
    if (job != NULL)
        mm_file_job_free (job);
    mm_start_file (session);
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
static void
mm_request_done (mm_session_t *session, http_response_t *response)
{
    mm_job_t *job = session->active;
    g_autofree char *summary = mm_api_response_summary (response);
    g_autoptr (GError) error = NULL;
    JsonParser *parser;
    gboolean ok;

    mm_trace (session, job, summary);
    parser = mm_json_response (response, &error);
    ok = parser != NULL && mm_result (session, job, json_parser_get_root (parser));
    g_clear_object (&parser);
    // Sent now in place of later: only then is the one put off taken away.
    if (ok && job->scheduled_id != NULL && job->operation == MM_SEND)
        mm_scheduled_sent (session, job->scheduled_id);

    if (!ok)
    {
        const long status = response->status;

        session->stopped |= status == 401
            || (status == 403 && !mm_job_may_be_denied (job))
            || (status != 429 && !session->ready);
        if (status == 429)
        {
            session->retry_at = g_get_monotonic_time ()
                + mm_retry_after (session, response) * G_USEC_PER_SEC;
            if (mm_job_is_read (job))
            {
                g_queue_push_head (&session->queue, job);
                job = NULL;
            }
        }
        if (job != NULL)
        {
            job->unknown = status == 404;
            job->denied = status >= 400 && status < 500 && status != 401 && status != 429;
            // Groups a server does not have, as with no license; another answer is a failure.
            if (job->operation == MM_GROUPS)
                job->denied = status == 403 || status == 404 || status == 501;
            mm_job_failed (session, job);
        }
        if (session->stopped)
        {
            ws_worker_stop (session->ws);
            mm_clear_queue (session);
        }

        // Never expose an error string supplied by the server or curl on the screen. A server with
        // no groups, as with no license, has not failed.
        // Nor one with no custom emoji, or with the saved messages not to be had.
        if (!(job != NULL && (job->operation == MM_GROUPS || job->operation == MM_EMOJI || job->operation == MM_SAVED_IDS)
              && (status == 403 || status == 404 || status == 501))
            && !(job != NULL && job->operation == MM_MENTION_ME && !session->stopped && status != 429))
            mm_status (session, status == 401 ? "Session expired. Use File > Sign in."
                        : status == 429 ? "Rate limited. Wait before trying again."
                        : status == 403 && session->stopped ? "Access denied. Check permissions and restart."
                        : job != NULL && job->operation == MM_SEND ? "Message delivery failed."
                        : job != NULL && job->operation == MM_EDIT ? "Message update failed."
                        : job != NULL && job->operation == MM_DELETE ? "Message deletion failed."
                        : job != NULL && job->operation == MM_SET_STATUS ? "Status change failed."
                        : job != NULL && job->operation == MM_HEADER ? "Channel header change failed."
                        : job != NULL && (job->operation == MM_PIN || job->operation == MM_UNPIN) ? "Pin failed."
                        : job != NULL && (job->operation == MM_SAVE || job->operation == MM_UNSAVE) ? "Save failed."
                        : job != NULL && (job->operation == MM_COMMAND || job->operation == MM_COMMANDS) ? "Command failed."
                        : job != NULL && mm_job_is_of_threads (job) ? "Threads request failed."
                        : job != NULL && job->reaction != NULL ? "Reaction failed."
                        : job != NULL && job->operation == MM_SEARCH ? "Search failed."
                        : job != NULL && mm_job_is_of_channel (job) ? "Channel request failed."
                        : "Mattermost request failed.");
    }
    else if (g_queue_is_empty (&session->queue) && !session->ready && !session->stopped)
    {
        session->ready = TRUE;
        mm_start_ws (session);
        // Not needed to start: the chat goes on without them.
        mm_load_saved (session);
        mm_load_emoji (session);
        mm_status (session, "REST connected");
        session->notify (MM_CHANNELS, NULL, session->notify_data);
    }
    else if (session->ready && !session->stopped)
        mm_status (session, "REST connected");

    session->active = NULL;
    if (job != NULL)
        mm_job_free (job);
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
static void
mm_done (GPtrArray *done, void *data)
{
    mm_session_t *session = data;

    for (guint i = 0; i < done->len; i++)
    {
        const http_done_t *result = g_ptr_array_index (done, i);

        if (session->file_active != NULL && result->id == session->file_serial)
            mm_file_done (session, result->response);
        else
            mm_request_done (session, result->response);
    }
    g_ptr_array_free (done, TRUE);
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_available (mm_session_t *session)
{
    return !session->stopped && g_get_monotonic_time () >= session->retry_at;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_start_next (mm_session_t *session)
{
    if (session->active != NULL || !mm_available (session))
        return;
    // A list put off while the server was not to be asked
    if (session->scheduled_stale && session->ready)
    {
        // It starts the next request itself.
        mm_scheduled_load (session);
        return;
    }

    while (!g_queue_is_empty (&session->queue))
    {
        mm_job_t *job = g_queue_pop_head (&session->queue);
        g_autoptr (GError) error = NULL;
        http_request_t *request;

        if ((job->operation == MM_SYNC || job->operation == MM_THREAD) && job->channel->gone)
        {
            mm_job_free (job);
            continue;
        }
        // A search another one has replaced is not asked for: its answer would not count.
        if ((job->operation == MM_SEARCH || job->operation == MM_GROUPS || job->operation == MM_MENTION_ME)
            && job->search != session->search)
        {
            mm_job_free (job);
            continue;
        }
        if ((job->operation == MM_VIEW || job->operation == MM_POSTS || job->operation == MM_BEFORE)
            && session->selected != job->channel)
        {
            if (job->operation != MM_VIEW)
                job->channel->loading = FALSE;
            mm_job_free (job);
            continue;
        }
        if (job->reaction != NULL)
        {
            const post_t *post = mm_find_post (job->channel, job->post_id, NULL);

            // Gone while the request waited
            if (job->channel->gone || post == NULL || post->deleted)
            {
                mm_react_done (session, job, FALSE);
                mm_job_free (job);
                continue;
            }
        }
        request = mm_api_request_new (session->host, session->token_file,
                                      mm_job_method (job),
                                      job->path, job->body, &error);
        if (request == NULL)
        {
            session->stopped = TRUE;
            mm_job_failed (session, job);
            mm_job_free (job);
            mm_clear_queue (session);
            mm_status (session, "Check the HTTPS host and private token file, then restart.");
            return;
        }
        session->active = job;
        mm_trace (session, job, NULL);
        http_worker_start (session->worker, ++session->serial, request);
        return;
    }
}

/* --------------------------------------------------------------------------------------------- */
void
mm_start_file (mm_session_t *session)
{
    mm_file_job_t *job;

    while (session->file_active == NULL && mm_available (session)
           && (job = g_queue_pop_head (&session->file_queue)) != NULL)
    {
        g_autofree char *path = NULL;
        http_request_t *request;
        GBytes *data = NULL;

        if (job->upload != NULL)
        {
            const post_file_t *file = g_ptr_array_index (job->upload->files, job->upload->ids->len);
            g_autofree char *channel = mm_url_part (job->upload->channel->id);
            g_autofree char *name = mm_url_part (file->name);

            path = g_strdup_printf ("/files?channel_id=%s&filename=%s", channel, name);
            data = file->data;
        }
        else
        {
            g_autofree char *id = mm_url_part (job->file_id);

            path = g_strdup_printf ("/files/%s", id);
        }
        request = mm_api_file_request (session->host, session->token_file, path, data, NULL);
        if (request == NULL)
        {
            mm_file_job_failed (session, job);
            continue;
        }
        session->file_active = job;
        session->file_serial = ++session->serial;
        http_worker_start (session->worker, session->file_serial, request);
    }
}

/* --------------------------------------------------------------------------------------------- */
static void
mm_commands_free (gpointer commands)
{
    if (commands != NULL)
        g_ptr_array_unref (commands);
}

/* --------------------------------------------------------------------------------------------- */
mm_session_t *
mm_session_new (const char *host, const char *token_file, const char *cache_dir,
                mm_event_fn notify, void *data, GError **error)
{
    g_autofree char *curl_error = NULL;
    const http_curl_t *curl = http_curl_load (&curl_error);
    mm_session_t *session;

    if (curl == NULL)
    {
        g_set_error_literal (error, G_IO_CHANNEL_ERROR, G_IO_CHANNEL_ERROR_FAILED,
                             "Mattermost needs a supported libcurl.");
        return NULL;
    }

    session = g_new0 (mm_session_t, 1);
    session->worker = http_worker_new (curl, cache_dir, HTTP_RESPONSE_MAX_BYTES, mm_done, session, error);
    if (session->worker == NULL)
    {
        g_free (session);
        return NULL;
    }

    session->host = g_strdup (host);
    session->curl = curl;
    session->token_file = g_strdup (token_file);
    session->channels = g_ptr_array_new_with_free_func (channel_free);
    session->trace = g_ptr_array_new_with_free_func (post_free);
    session->found = g_ptr_array_new_with_free_func (mm_found_free);
    session->choices = g_ptr_array_new_with_free_func (mm_choice_free);
    session->left = g_ptr_array_new_with_free_func (channel_free);
    session->teams = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
    session->users = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
    session->full_names = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
    session->threads_touched = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
    session->threads_read = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
    session->saved = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
    session->emoji = g_ptr_array_new_with_free_func (g_free);
    session->emoji_known = g_hash_table_new (g_str_hash, g_str_equal);
    session->saved_listed = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
    session->statuses = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
    session->asked_users = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
    session->bots = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
    session->typing = mm_typing_new ();
    session->team_names = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
    session->commands = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, mm_commands_free);
    session->scheduled_seen = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
    session->scheduled_gone = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
    session->threads = g_ptr_array_new_with_free_func (thread_free);
    session->asked = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, mm_asked_free);
    session->notify = notify;
    session->notify_data = data;
    session->status = "Connecting to Mattermost...";
    mm_queue (session, MM_ME, g_strdup ("/users/me"), NULL, FALSE);
    mm_start_next (session);
    return session;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_free (mm_session_t *session)
{
    if (session == NULL)
        return;

    ws_worker_free (session->ws);
    http_worker_free (session->worker);
    if (session->active != NULL)
        mm_job_free (session->active);
    g_queue_clear_full (&session->queue, (GDestroyNotify) mm_job_free);
    g_clear_pointer (&session->file_active, mm_file_job_free);
    g_queue_clear_full (&session->file_queue, (GDestroyNotify) mm_file_job_free);
    g_free (session->downloaded);
    g_ptr_array_unref (session->channels);
    g_ptr_array_unref (session->trace);
    g_ptr_array_unref (session->found);
    g_ptr_array_unref (session->choices);
    g_ptr_array_unref (session->left);
    g_hash_table_unref (session->teams);
    g_hash_table_unref (session->users);
    g_hash_table_unref (session->full_names);
    g_hash_table_unref (session->asked);
    g_ptr_array_unref (session->threads);
    g_hash_table_unref (session->commands);
    g_hash_table_unref (session->scheduled_seen);
    g_hash_table_unref (session->scheduled_gone);
    if (session->scheduled != NULL)
        g_ptr_array_unref (session->scheduled);
    g_free (session->outsiders_of);
    if (session->outsiders != NULL)
        g_ptr_array_unref (session->outsiders);
    g_hash_table_unref (session->team_names);
    g_hash_table_unref (session->statuses);
    g_hash_table_unref (session->bots);
    g_hash_table_unref (session->asked_users);
    g_ptr_array_unref (session->typing);
    g_free (session->typed_in);
    g_free (session->last_team);
    g_hash_table_unref (session->threads_read);
    g_hash_table_unref (session->saved);
    g_hash_table_unref (session->emoji_known);
    g_clear_pointer (&session->emoji_round, g_hash_table_unref);
    g_ptr_array_unref (session->emoji);
    g_hash_table_unref (session->saved_listed);
    g_hash_table_unref (session->threads_touched);
    g_free (session->token_file);
    g_free (session->host);
    g_free (session->me);
    g_free (session->me_handle);
    g_free (session->thread_kept_unread);
    g_clear_pointer (&session->mention_words, g_ptr_array_unref);
    g_free (session->mention_first);
    for (guint i = 0; i < G_N_ELEMENTS (session->located); i++)
        g_free (session->located[i]);
    g_free (session);
}

/* --------------------------------------------------------------------------------------------- */
const GPtrArray *
mm_session_trace (const mm_session_t *session)
{
    return session->trace;
}

/* --------------------------------------------------------------------------------------------- */
const char *
mm_session_status (const mm_session_t *session)
{
    return session->ws_status != NULL && g_strcmp0 (session->status, "REST connected") == 0
        ? session->ws_status : session->status;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_online (const mm_session_t *session)
{
    return session->ready && !session->stopped && session->ws_online;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_ready (mm_session_t *session)
{
    return session->ready && mm_available (session);
}

/* --------------------------------------------------------------------------------------------- */
guint
mm_session_version (const mm_session_t *session)
{
    return session->version;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_resume (mm_session_t *session)
{
    if (session->retry_at == 0 || !mm_available (session))
        return;

    session->retry_at = 0;
    mm_start_file (session);
    mm_status (session, session->ready ? "REST connected" : "Connecting to Mattermost...");
    mm_start_next (session);
}

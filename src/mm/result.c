/* turbomost: the Mattermost session: what each answer changes. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/mm/private.h"

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_result (mm_session_t *session, const mm_job_t *job, JsonNode *root)
{
    JsonObject *object = JSON_NODE_HOLDS_OBJECT (root) ? json_node_get_object (root) : NULL;
    JsonArray *array = JSON_NODE_HOLDS_ARRAY (root) ? json_node_get_array (root) : NULL;

    switch (job->operation)
    {
    case MM_ME:
        if (object != NULL)
        {
            const char *id = mm_json_string (object, "id");
            const char *name = mm_json_string (object, "username");

            if (id != NULL && *id != '\0' && name != NULL)
            {
                session->me = g_strdup (id);
                session->me_handle = model_label (name);
                mm_mention_words (session, object);
                mm_remember_person (session, id, object);
                mm_queue (session, MM_TEAMS, g_strdup ("/users/me/teams"), NULL, FALSE);
                return TRUE;
            }
        }
        return FALSE;
    case MM_TEAMS:
    case MM_USERS:
        if (array == NULL || !mm_people (session, array, job->operation == MM_TEAMS))
            return FALSE;
        if (job->operation == MM_USERS)
            mm_refresh_names (session);
        return TRUE;
    case MM_TEAM_CHANNELS:
    {
        g_autoptr (GPtrArray) channels = mm_json_channels (root, NULL);

        if (channels == NULL)
            return FALSE;
        mm_add_channels (session, job->team_id, job->team, channels);
        return TRUE;
    }
    case MM_MEMBERS:
        if (array != NULL)
        {
            guint i;

            for (i = 0; i < json_array_get_length (array); i++)
            {
                JsonNode *node = json_array_get_element (array, i);
                JsonObject *member = JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
                const char *id = member != NULL ? mm_json_string (member, "channel_id") : NULL;
                channel_t *channel = id != NULL ? mm_find_channel (session, id) : NULL;

                if (channel != NULL)
                {
                    channel->unread =
                        MAX (0, channel->total_posts - MAX (0, mm_json_integer (member, "msg_count")));
                    channel->mentions = MAX (0, mm_json_integer (member, "mention_count"));
                    channel->viewed_ms = MAX (0, mm_json_integer (member, "last_viewed_at"));
                }
            }
            return TRUE;
        }
        return FALSE;
    case MM_SYNC:
    case MM_THREAD:
    {
        g_autoptr (GPtrArray) posts = mm_json_posts (root, NULL);

        if (posts == NULL)
            return FALSE;
        while (posts->len != 0)
        {
            post_t *post = g_ptr_array_steal_index (posts, 0);

            if (job->operation == MM_SYNC)
                job->channel->since_ms = MAX (job->channel->since_ms, post->update_ms);
            mm_merge_post (session, job->channel, post, NULL);
        }
        if (job->operation == MM_SYNC)
            job->channel->sync_epoch = job->epoch;
        session->notify (MM_POST, job->channel, session->notify_data);
        return TRUE;
    }
    case MM_POSTS:
    case MM_BEFORE:
    {
        g_autoptr (GPtrArray) posts = mm_json_posts (root, NULL);

        if (posts == NULL)
            return FALSE;
        mm_add_posts (session, job, posts);
        return TRUE;
    }
    case MM_EDIT:
        if (object != NULL && g_strcmp0 (mm_json_string (object, "id"), job->post_id) == 0)
        {
            post_t *post = mm_json_post (object);

            if (post != NULL)
            {
                if (post->edit_ms == 0)
                    post->edit_ms = post->update_ms;
                mm_merge_post (session, job->channel, post, job->edit_base);
                session->notify (MM_EDITED, job->channel, session->notify_data);
                return TRUE;
            }
        }
        return FALSE;
    case MM_DELETE:
    {
        post_t *post = mm_find_post (job->channel, job->post_id, NULL);

        if (object == NULL)
            return FALSE;
        if (post != NULL)
            channel_delete_post (job->channel, post);
        mm_forget_threads (session, NULL, job->post_id);
        session->notify (MM_POST, job->channel, session->notify_data);
        return TRUE;
    }
    case MM_SEND:
        if (object != NULL)
        {
            post_t *post = mm_json_post (object);

            if (post != NULL)
            {
                post_t *existing = mm_find_post (job->channel, post->id, NULL);

                if (existing != NULL && existing != job->pending)
                {
                    guint index;

                    if (g_ptr_array_find (job->channel->posts, existing, &index))
                        g_ptr_array_steal_index (job->channel->posts, index);
                    if (existing->edit_ms > post->edit_ms
                        || (existing->edit_ms == post->edit_ms && existing->update_ms >= post->update_ms))
                    {
                        post_free (post);
                        post = existing;
                    }
                    else
                        post_free (existing);
                }
                if (existing == job->pending && (post->edit_ms < existing->edit_ms
                     || (post->edit_ms == existing->edit_ms && post->update_ms <= existing->update_ms)))
                {
                    post_free (post);
                    return TRUE;
                }
                g_free (job->pending->id);
                job->pending->id = g_steal_pointer (&post->id);
                g_free (job->pending->text);
                job->pending->text = g_steal_pointer (&post->text);
                g_clear_pointer (&job->pending->attachments, g_ptr_array_unref);
                job->pending->attachments = g_steal_pointer (&post->attachments);
                if (post->files != NULL)
                {
                    g_clear_pointer (&job->pending->files, g_ptr_array_unref);
                    job->pending->files = g_steal_pointer (&post->files);
                }
                job->pending->update_ms = post->update_ms;
                job->pending->edit_ms = post->edit_ms;
                job->pending->deleted = post->deleted;
                mm_set_post_time (job->channel, job->pending, post->time_ms);
                job->pending->delivery = POST_DELIVERED;
                post_free (post);
                session->notify (MM_POST, job->channel, session->notify_data);
                return TRUE;
            }
        }
        return FALSE;
    case MM_MENTION_ME:
        if (object == NULL)
            return FALSE;
        if (job->search == session->search)
        {
            mm_mention_words (session, object);
            mm_mentions_groups (session);
        }
        return TRUE;
    case MM_GROUPS:
        if (array == NULL)
            return FALSE;
        if (job->search == session->search)
            mm_mentions_search (session, array);
        return TRUE;
    case MM_SEARCH:
    {
        g_autoptr (GPtrArray) posts = mm_json_posts (root, NULL);

        if (posts == NULL)
            return FALSE;
        if (job->search == session->search)
        {
            session->search_left--;
            if (mm_list_restarted (session, job))
            {
                session->notify (MM_FOUND, NULL, session->notify_data);
                return TRUE;
            }
            if (job->mention != NULL)
            {
                const guint found = posts->len;

                mm_mentions_only (session, job, posts);
                mm_mentions_next (session, job, found);
            }
            mm_list_next (session, job, posts->len);
            // The list of the saved ones tells which are; the pinned ones of a channel, which are.
            if (job->paged)
                mm_saved_found (session, posts);
            if (job->channel != NULL && job->mention == NULL)
                mm_pinned_whole (session, job, posts);
            mm_add_found (session, posts);
            // All of the saved ones came: those not among them are not saved.
            if (job->paged && session->search_left == 0 && session->search_failed == 0)
                mm_saved_whole (session);
            session->notify (MM_FOUND, NULL, session->notify_data);
        }
        return TRUE;
    }
    case MM_RELIST:
    {
        g_autoptr (GPtrArray) channels = mm_json_channels (root, NULL);

        if (channels == NULL)
            return FALSE;
        mm_relist (session, job->team_id, channels);
        return TRUE;
    }
    case MM_JOIN:
        // Joined: the rest is as with a channel someone else added the user to.
        mm_fetch_channel (session, job->channel_id, TRUE, FALSE, NULL);
        return object != NULL;
    case MM_MEMBER:
        if (object != NULL && g_strcmp0 (mm_json_string (object, "channel_id"), job->channel_id) == 0)
        {
            g_autofree char *part = mm_url_part (job->channel_id);
            mm_job_t *next = mm_queue (session, MM_CHANNEL, g_strdup_printf ("/channels/%s", part),
                                       NULL, TRUE);

            next->channel_id = g_strdup (job->channel_id);
            next->open = job->open;
            next->announce = job->announce;
            next->notice = g_strdup (job->notice);
            next->unread = MAX (0, mm_json_integer (object, "msg_count"));  // read so far
            next->mentions = MAX (0, mm_json_integer (object, "mention_count"));
            next->viewed_ms = MAX (0, mm_json_integer (object, "last_viewed_at"));
            return TRUE;
        }
        return FALSE;
    case MM_CHANNEL:
    case MM_CREATE:
    case MM_DIRECT:
    {
        const gboolean known = object != NULL && mm_json_string (object, "id") != NULL
            && mm_find_channel (session, mm_json_string (object, "id")) != NULL;
        channel_t *channel = object != NULL && mm_json_integer (object, "delete_at") == 0
            ? mm_add_channel (session, object) : NULL;

        if (channel == NULL)
            return FALSE;
        if (job->operation == MM_CHANNEL && !known)
        {
            channel->unread = MAX (0, channel->total_posts - job->unread);
            channel->mentions = job->mentions;
            channel->viewed_ms = job->viewed_ms;
        }
        if ((job->operation != MM_CHANNEL || job->open) && !mm_job_is_late (job))
            session->notify (MM_OPENED, channel, session->notify_data);
        else
            session->notify (MM_CHANNELS, NULL, session->notify_data);
        if (job->announce && !known
            && mm_session_notifies (session, channel, NULL, channel->mentions > 0))
            mm_tell (session, channel, job->notice, NULL, NULL);
        return TRUE;
    }
    case MM_FIND_CHANNELS:
    case MM_FIND_PEOPLE:
        return mm_add_choices (session, job, array);
    case MM_CHANNEL_USERS:
        return mm_add_members (session, job, array);
    case MM_LOCATE:
    {
        post_t *post = object != NULL ? mm_json_post (object) : NULL;

        if (post == NULL || post->channel_id == NULL)
        {
            if (post != NULL)
                post_free (post);
            return FALSE;
        }
        for (guint i = 0; i < G_N_ELEMENTS (session->located); i++)
            g_clear_pointer (&session->located[i], g_free);
        session->located[0] = g_strdup (post->channel_id);
        session->located[1] = g_strdup (post->id);
        session->located[2] = g_strdup (post->root_id);
        post_free (post);
        session->notify (MM_LOCATED, NULL, session->notify_data);
        return TRUE;
    }
    case MM_REACT:
    case MM_UNREACT:
    {
        post_t *post = mm_find_post (job->channel, job->post_id, NULL);

        if (object == NULL)
            return FALSE;
        // A copy of the message older than this does not take it away.
        if (post != NULL)
            post->update_ms = MAX (post->update_ms, mm_json_integer (object, "create_at"));
        mm_react_done (session, job, TRUE);
        return TRUE;
    }
    case MM_STATUSES:
        return array != NULL && mm_statuses_list (session, job, array);
    case MM_SET_STATUS:
        return object != NULL && mm_status_set (session, job, object);
    case MM_COMMANDS:
        return array != NULL && mm_commands_list (session, job, array);
    case MM_OUTSIDERS:
        return object != NULL && mm_outsiders_came (session, job, object);
    case MM_COMMAND:
        return object != NULL && mm_command_done (session, job, object);
    case MM_PERSON:
    {
        const char *id = object != NULL ? mm_json_string (object, "id") : NULL;

        if (id == NULL || *id == '\0')
            return FALSE;
        if (!mm_job_is_late (job))
            mm_queue (session, MM_DIRECT, g_strdup ("/channels/direct"),
                      mm_json_direct_body (session->me, id), FALSE)->asked_at = job->asked_at;
        return TRUE;
    }
    case MM_CHANNEL_NAME:
    {
        const char *id = object != NULL ? mm_json_string (object, "id") : NULL;

        if (id == NULL || *id == '\0')
            return FALSE;
        mm_fetch_channel (session, id, !mm_job_is_late (job), FALSE, NULL);
        return TRUE;
    }
    case MM_CONFIG:
        return object != NULL && mm_threads_config (session, object);
    case MM_THREADS:
        return object != NULL && mm_threads_list (session, job, object);
    case MM_THREAD_READ:
    case MM_THREAD_UNREAD:
        if (object != NULL)
            mm_thread_was_read (session, job, object);
        return object != NULL;
    case MM_UNFOLLOW:
        return object != NULL;
    case MM_FOLLOW:
        // The thread itself comes with the list.
        mm_session_load_threads (session);
        return object != NULL;
    case MM_LEAVE:
        mm_drop_channel (session, job->channel);
        return TRUE;
    case MM_HEADER:
        if (object == NULL)
            return FALSE;
        mm_channel_updated (session, object);
        return TRUE;
    case MM_SCHEDULED:
        return object != NULL && mm_scheduled_list (session, job, object);
    case MM_SCHEDULE:
    case MM_RESCHEDULE:
    case MM_UNSCHEDULE:
        return mm_scheduled_done (session, job, object);
    case MM_EMOJI:
        if (array == NULL)
            return FALSE;
        mm_emoji_page (session, job, array);
        return TRUE;
    case MM_SAVED_IDS:
        if (array == NULL)
            return FALSE;
        mm_saved_list (session, job, array);
        return TRUE;
    case MM_PIN:
    case MM_UNPIN:
    case MM_SAVE:
    case MM_UNSAVE:
        mm_pin_or_save_done (session, job);
        return TRUE;
    case MM_UNREAD:
        if (object == NULL)
            return FALSE;
        mm_channel_unread_at (session, job->channel, object);
        return TRUE;
    case MM_VIEW:
        job->channel->unread = job->unread;
        job->channel->mentions = job->mentions;
        session->notify (MM_CHANNELS, NULL, session->notify_data);
        return TRUE;
    default:
        return FALSE;
    }
}

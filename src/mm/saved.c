/* turbomost: the Mattermost session: messages pinned to a channel and saved by the user. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/mm/private.h"

/* --------------------------------------------------------------------------------------------- */
/* The messages loaded are marked as saved or not, as the set has them. */

static void
mm_post_saved_all (mm_session_t *session)
{
    for (guint i = 0; i < session->channels->len; i++)
    {
        channel_t *channel = g_ptr_array_index (session->channels, i);
        gboolean changed = FALSE;

        for (guint j = 0; j < channel->posts->len; j++)
        {
            post_t *post = g_ptr_array_index (channel->posts, j);
            const gboolean saved = post->id != NULL && g_hash_table_contains (session->saved, post->id);

            changed |= post->saved != saved;
            post->saved = saved;
        }
        if (changed)
            session->notify (MM_POST, channel, session->notify_data);
    }
    // The first messages of the threads are copies of their own.
    for (guint i = 0; i < session->threads->len; i++)
        mm_post_saved (session, ((thread_t *) g_ptr_array_index (session->threads, i))->root);
}

/* --------------------------------------------------------------------------------------------- */
/* Preferences of the category of the saved messages, as the server lists them: those of @add are
   saved now, else not any more. */

void
mm_saved_preferences (mm_session_t *session, JsonArray *preferences, gboolean add)
{
    for (guint i = 0; preferences != NULL && i < json_array_get_length (preferences); i++)
    {
        JsonNode *node = json_array_get_element (preferences, i);
        JsonObject *preference = JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
        const char *name = preference != NULL ? mm_json_string (preference, "name") : NULL;

        if (name == NULL || *name == '\0'
            || g_strcmp0 (mm_json_string (preference, "category"), "flagged_post") != 0)
            continue;
        if (add && g_strcmp0 (mm_json_string (preference, "value"), "false") != 0)
            g_hash_table_add (session->saved, g_strdup (name));
        else
            g_hash_table_remove (session->saved, name);
    }
    mm_post_saved_all (session);
}

/* --------------------------------------------------------------------------------------------- */
/* Those the user saved, asked for once the chat is there and after a break of the connection */

void
mm_load_saved (mm_session_t *session)
{
    mm_job_t *job;

    // One not sent yet tells as much.
    for (GList *l = session->queue.head; l != NULL; l = l->next)
        if (((const mm_job_t *) l->data)->operation == MM_SAVED_IDS)
            return;
    job = mm_queue (session, MM_SAVED_IDS, g_strdup ("/users/me/preferences/flagged_post"), NULL, FALSE);
    job->page = session->saved_told;
}

/* --------------------------------------------------------------------------------------------- */
/* A change on its way is shown. */

static void
mm_saved_shown (mm_session_t *session, const mm_job_t *change)
{
    if (change->operation == MM_SAVE)
        g_hash_table_add (session->saved, g_strdup (change->post_id));
    else if (change->operation == MM_UNSAVE)
        g_hash_table_remove (session->saved, change->post_id);
}

/* --------------------------------------------------------------------------------------------- */
/* A change on its way is so here again. */

static void
mm_saved_again (mm_session_t *session, mm_job_t *change)
{
    if (change->operation == MM_SAVE || change->operation == MM_UNSAVE)
        change->was = g_hash_table_contains (session->saved, change->post_id);
    if (change->operation == MM_SAVE)
        g_hash_table_add (session->saved, g_strdup (change->post_id));
    else if (change->operation == MM_UNSAVE)
        g_hash_table_remove (session->saved, change->post_id);
}

/* --------------------------------------------------------------------------------------------- */
/* The list of them came: it is all of them, but for what events told of after it was asked for,
   and for the changes on their way. */

void
mm_saved_list (mm_session_t *session, const mm_job_t *job, JsonArray *preferences)
{
    if (job->page != session->saved_told)
    {
        mm_load_saved (session);
        mm_start_next (session);
        return;
    }
    g_hash_table_remove_all (session->saved);
    mm_saved_preferences (session, preferences, TRUE);
    if (session->active != NULL)
        mm_saved_again (session, session->active);
    for (GList *l = session->queue.head; l != NULL; l = l->next)
        mm_saved_again (session, l->data);
    mm_post_saved_all (session);
}

/* --------------------------------------------------------------------------------------------- */
/* A page of the list of the saved messages came: they are saved, but for those being unsaved. */

void
mm_saved_found (mm_session_t *session, const GPtrArray *posts)
{
    for (guint i = 0; i < posts->len; i++)
    {
        const post_t *post = g_ptr_array_index ((GPtrArray *) posts, i);

        if (post->id == NULL)
            continue;
        g_hash_table_add (session->saved_listed, g_strdup (post->id));
        // Saved, as the server has it: a change on its way stays shown, and is undone to this.
        if (!mm_pin_or_save_told (session, post->id, TRUE, TRUE))
            g_hash_table_add (session->saved, g_strdup (post->id));
    }
    mm_post_saved_all (session);
}

/* --------------------------------------------------------------------------------------------- */
/* What an event told: the changes on their way for these are not undone if refused. */

void
mm_saved_told (mm_session_t *session, JsonArray *preferences, gboolean add)
{
    gboolean saves = FALSE;

    // Other preferences are not of these.
    for (guint i = 0; preferences != NULL && i < json_array_get_length (preferences) && !saves; i++)
    {
        JsonNode *node = json_array_get_element (preferences, i);

        saves = JSON_NODE_HOLDS_OBJECT (node)
            && g_strcmp0 (mm_json_string (json_node_get_object (node), "category"), "flagged_post") == 0;
    }
    if (!saves)
        return;
    session->saved_told++;
    for (guint i = 0; preferences != NULL && i < json_array_get_length (preferences); i++)
    {
        JsonNode *node = json_array_get_element (preferences, i);
        JsonObject *preference = JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
        const char *name = preference != NULL ? mm_json_string (preference, "name") : NULL;

        if (name != NULL && g_strcmp0 (mm_json_string (preference, "category"), "flagged_post") == 0)
            (void) mm_pin_or_save_told (session, name, TRUE,
                                             add && g_strcmp0 (mm_json_string (preference, "value"), "false") != 0);
    }
    mm_saved_preferences (session, preferences, add);
    // A change on its way stays shown.
    if (session->active != NULL)
        mm_saved_shown (session, session->active);
    for (GList *l = session->queue.head; l != NULL; l = l->next)
        mm_saved_shown (session, l->data);
    mm_post_saved_all (session);
}

/* --------------------------------------------------------------------------------------------- */
/* The server told that the message is @state now. A change of the user's on its way is still what
   is shown, and what it is undone to if refused is this. TRUE if there is one. */

gboolean
mm_pin_or_save_told (mm_session_t *session, const char *id, gboolean save, gboolean state)
{
    mm_job_t *active = session->active;
    gboolean waiting = FALSE;

    if (active != NULL && g_strcmp0 (active->post_id, id) == 0
        && (save ? active->operation == MM_SAVE || active->operation == MM_UNSAVE
                 : active->operation == MM_PIN || active->operation == MM_UNPIN))
    {
        active->was = state;
        waiting = TRUE;
    }
    for (GList *l = session->queue.head; l != NULL; l = l->next)
    {
        mm_job_t *job = l->data;

        if (g_strcmp0 (job->post_id, id) == 0
            && (save ? job->operation == MM_SAVE || job->operation == MM_UNSAVE
                     : job->operation == MM_PIN || job->operation == MM_UNPIN))
        {
            job->was = state;
            waiting = TRUE;
        }
    }
    return waiting;
}

/* --------------------------------------------------------------------------------------------- */
/* A post loaded is marked as the set has it. */

void
mm_post_saved (const mm_session_t *session, post_t *post)
{
    post->saved = post->id != NULL && g_hash_table_contains (session->saved, post->id);
}

/* --------------------------------------------------------------------------------------------- */

static void
mm_set_pinned (mm_session_t *session, const char *channel_id, const char *id, gboolean pinned)
{
    channel_t *channel = channel_id != NULL ? mm_find_channel (session, channel_id) : NULL;
    post_t *post = channel != NULL ? mm_find_post (channel, id, NULL) : NULL;

    if (post == NULL || post->pinned == pinned)
        return;
    post->pinned = pinned;
    session->notify (MM_POST, channel, session->notify_data);
}

/* --------------------------------------------------------------------------------------------- */

static void
mm_set_saved (mm_session_t *session, const char *id, gboolean saved)
{
    if (saved)
        g_hash_table_add (session->saved, g_strdup (id));
    else
        g_hash_table_remove (session->saved, id);
    mm_post_saved_all (session);
}

/* --------------------------------------------------------------------------------------------- */
/* Whether a change of the kind asked for this message is on its way: another one waits for it, so
   that what the server refuses is undone to what it was. */

static gboolean
mm_pin_or_save_pending (const mm_session_t *session, const char *id, gboolean save)
{
    const mm_job_t *active = session->active;

    if (active != NULL && g_strcmp0 (active->post_id, id) == 0
        && (save ? active->operation == MM_SAVE || active->operation == MM_UNSAVE
                 : active->operation == MM_PIN || active->operation == MM_UNPIN))
        return TRUE;
    for (GList *l = session->queue.head; l != NULL; l = l->next)
    {
        const mm_job_t *job = l->data;

        if (g_strcmp0 (job->post_id, id) == 0
            && (save ? job->operation == MM_SAVE || job->operation == MM_UNSAVE
                     : job->operation == MM_PIN || job->operation == MM_UNPIN))
            return TRUE;
    }
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_pin (mm_session_t *session, const channel_t *channel, const post_t *post, gboolean pin)
{
    g_autofree char *id = NULL;
    mm_job_t *job;

    if (channel == NULL || channel->id == NULL || post == NULL || post->id == NULL || post->ephemeral
        || post->delivery != POST_DELIVERED || !session->ready || !mm_available (session)
        || mm_pin_or_save_pending (session, post->id, FALSE))
        return FALSE;
    id = mm_url_part (post->id);
    job = mm_queue (session, pin ? MM_PIN : MM_UNPIN,
                    g_strdup_printf ("/posts/%s/%s", id, pin ? "pin" : "unpin"), g_strdup ("{}"), FALSE);
    job->post_id = g_strdup (post->id);
    job->channel_id = g_strdup (channel->id);
    job->was = post->pinned;
    mm_set_pinned (session, channel->id, post->id, pin);
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_save (mm_session_t *session, const post_t *post, gboolean save)
{
    g_autofree char *me = NULL;
    mm_job_t *job;

    if (post == NULL || post->id == NULL || post->ephemeral || post->delivery != POST_DELIVERED
        || session->me == NULL || !session->ready || !mm_available (session)
        || mm_pin_or_save_pending (session, post->id, TRUE))
        return FALSE;
    me = mm_url_part (session->me);
    job = mm_queue (session, save ? MM_SAVE : MM_UNSAVE,
                    g_strdup_printf ("/users/%s/preferences%s", me, save ? "" : "/delete"),
                    mm_json_saved_body (session->me, post->id), FALSE);
    job->post_id = g_strdup (post->id);
    job->was = g_hash_table_contains (session->saved, post->id);
    mm_set_saved (session, post->id, save);
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
/* What the server did is so here too, whatever a list of the saved ones came with meanwhile. */

void
mm_pin_or_save_done (mm_session_t *session, const mm_job_t *job)
{
    if (job->operation == MM_PIN || job->operation == MM_UNPIN)
        mm_set_pinned (session, job->channel_id, job->post_id, job->operation == MM_PIN);
    else
    {
        // A list of them on its way is older than this.
        session->saved_told++;
        mm_set_saved (session, job->post_id, job->operation == MM_SAVE);
    }
}

/* --------------------------------------------------------------------------------------------- */
/* What the server refused is as it was. */

void
mm_pin_or_save_failed (mm_session_t *session, const mm_job_t *job)
{
    if (job->operation == MM_PIN || job->operation == MM_UNPIN)
        mm_set_pinned (session, job->channel_id, job->post_id, job->was);
    else
        mm_set_saved (session, job->post_id, job->was);
}

/* --------------------------------------------------------------------------------------------- */
/* A list of messages, as a search finds them */

static gboolean
mm_list_posts (mm_session_t *session, char *path, gboolean paged, channel_t *channel)
{
    mm_job_t *job;

    session->search++;
    session->search_left = 0;
    session->search_failed = 0;
    g_ptr_array_set_size (session->found, 0);
    if (!session->ready || !mm_available (session))
    {
        g_free (path);
        return FALSE;
    }
    // After the changes asked for before it
    job = mm_queue (session, MM_SEARCH, paged ? g_strdup_printf ("%s&page=0", path) : g_strdup (path), NULL, FALSE);
    g_free (path);
    job->paged = paged;
    // The events of saves, or the copies that told of pins, before it
    job->told = paged ? session->saved_told : channel != NULL ? channel->pins_told : 0;
    job->channel = channel;
    if (paged)
        g_hash_table_remove_all (session->saved_listed);
    job->search = session->search;
    session->search_left = 1;
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_pinned (mm_session_t *session, channel_t *channel)
{
    g_autofree char *id = channel != NULL && channel->id != NULL ? mm_url_part (channel->id) : NULL;

    return id != NULL && mm_list_posts (session, g_strdup_printf ("/channels/%s/pinned", id), FALSE, channel);
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_saved (mm_session_t *session)
{
    g_autofree char *me = session->me != NULL ? mm_url_part (session->me) : NULL;

    return me != NULL
        && mm_list_posts (session, g_strdup_printf ("/users/%s/posts/flagged?per_page=%d", me, MM_SAVED_PAGE),
                          TRUE, NULL);
}

/* --------------------------------------------------------------------------------------------- */
/* After a page of a list that has them, of @found messages: the next one, if it may have more */

void
mm_list_next (mm_session_t *session, const mm_job_t *job, guint found)
{
    g_autofree char *base = NULL;
    mm_job_t *next;

    if (!job->paged || found < MM_SAVED_PAGE)
        return;
    if (job->page + 1 >= MM_SAVED_PAGES)
    {
        session->search_failed++;
        return;
    }
    base = g_strndup (job->path, (gsize) (g_strrstr (job->path, "&page=") - job->path));
    next = mm_queue (session, MM_SEARCH, g_strdup_printf ("%s&page=%u", base, job->page + 1), NULL, FALSE);
    next->paged = TRUE;
    next->told = job->told;
    next->page = job->page + 1;
    next->search = job->search;
    session->search_left++;
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
/* Events told of saves while a page of their list was on its way: the list begins again. */

gboolean
mm_list_restarted (mm_session_t *session, const mm_job_t *job)
{
    g_autofree char *base = NULL;
    mm_job_t *first;

    // The pinned ones of a channel, asked for again as they are
    if (!job->paged && job->channel != NULL && job->mention == NULL && job->told != job->channel->pins_told)
    {
        first = mm_queue (session, MM_SEARCH, g_strdup (job->path), NULL, FALSE);
        first->channel = job->channel;
        first->told = job->channel->pins_told;
        first->search = job->search;
        session->search_left++;
        mm_start_next (session);
        return TRUE;
    }
    if (!job->paged || job->told == session->saved_told)
        return FALSE;
    // The pages after it are of the list before.
    for (GList *l = session->queue.head; l != NULL;)
    {
        GList *next = l->next;
        mm_job_t *page = l->data;

        if (page->operation == MM_SEARCH && page->paged && page->search == job->search)
        {
            mm_job_free (page);
            g_queue_delete_link (&session->queue, l);
            session->search_left--;
        }
        l = next;
    }
    g_ptr_array_set_size (session->found, 0);
    g_hash_table_remove_all (session->saved_listed);
    base = g_strndup (job->path, (gsize) (g_strrstr (job->path, "&page=") - job->path));
    first = mm_queue (session, MM_SEARCH, g_strdup_printf ("%s&page=0", base), NULL, FALSE);
    first->paged = TRUE;
    first->told = session->saved_told;
    first->search = job->search;
    session->search_left++;
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
/* The whole list of the saved ones came: those not in it are not saved, but for the changes of
   the user's on their way. */

void
mm_saved_whole (mm_session_t *session)
{
    GHashTableIter iter;
    gpointer id;

    g_hash_table_iter_init (&iter, session->saved);
    while (g_hash_table_iter_next (&iter, &id, NULL))
        if (!g_hash_table_contains (session->saved_listed, id) && !mm_pin_or_save_told (session, id, TRUE, FALSE))
            g_hash_table_iter_remove (&iter);
    // Those being unsaved are not in the list: undone, they are not saved either.
    for (GList *l = session->queue.head; l != NULL; l = l->next)
    {
        const mm_job_t *change = l->data;

        if ((change->operation == MM_SAVE || change->operation == MM_UNSAVE)
            && !g_hash_table_contains (session->saved_listed, change->post_id))
            (void) mm_pin_or_save_told (session, change->post_id, TRUE, FALSE);
    }
    if (session->active != NULL && session->active->operation == MM_UNSAVE
        && !g_hash_table_contains (session->saved_listed, session->active->post_id))
        (void) mm_pin_or_save_told (session, session->active->post_id, TRUE, FALSE);
    if (session->active != NULL)
        mm_saved_shown (session, session->active);
    for (GList *l = session->queue.head; l != NULL; l = l->next)
        mm_saved_shown (session, l->data);
    mm_post_saved_all (session);
}

/* --------------------------------------------------------------------------------------------- */
/* The pinned ones of @channel came, all of them: the messages loaded are marked so, but for the
   changes of the user's on their way, and unless a copy told of a pin after it was asked for. */

void
mm_pinned_whole (mm_session_t *session, const mm_job_t *job, const GPtrArray *posts)
{
    g_autoptr (GHashTable) listed = g_hash_table_new (g_str_hash, g_str_equal);
    channel_t *channel = job->channel;
    gboolean changed = FALSE;

    for (guint i = 0; i < posts->len; i++)
    {
        const post_t *post = g_ptr_array_index ((GPtrArray *) posts, i);

        if (post->id != NULL)
            g_hash_table_add (listed, post->id);
    }
    for (guint i = 0; i < channel->posts->len; i++)
    {
        post_t *post = g_ptr_array_index (channel->posts, i);
        const gboolean pinned = post->id != NULL && g_hash_table_contains (listed, post->id);

        // A change on its way stays shown, and is undone to this if refused.
        if (post->id != NULL && !mm_pin_or_save_told (session, post->id, FALSE, pinned) && post->pinned != pinned)
        {
            post->pinned = pinned;
            changed = TRUE;
        }
    }
    if (changed)
        session->notify (MM_POST, channel, session->notify_data);
}

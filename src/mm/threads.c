/* turbomost: the Mattermost session: the threads the user follows. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/mm/private.h"

#define THREADS_PAGE 100  // of a team, the newest first
#define THREADS_PAGES 10
#define THREADS_COUNT 1000000  // more is shown as many

/* --------------------------------------------------------------------------------------------- */
static gint
mm_thread_newer (gconstpointer a, gconstpointer b)
{
    const thread_t *one = *(const thread_t *const *) a;
    const thread_t *other = *(const thread_t *const *) b;

    return one->last_reply_ms > other->last_reply_ms ? -1 : one->last_reply_ms < other->last_reply_ms;
}

/* --------------------------------------------------------------------------------------------- */
static thread_t *
mm_find_thread (const mm_session_t *session, const char *id, guint *index)
{
    for (guint i = 0; id != NULL && i < session->threads->len; i++)
    {
        thread_t *thread = g_ptr_array_index (session->threads, i);

        if (strcmp (thread->id, id) == 0)
        {
            if (index != NULL)
                *index = i;
            return thread;
        }
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */
/* One thread as the server tells of it. The people of a list come whole, those of an event may be
   IDs alone: copies of the unknown ones go to @ids, for a thread may be replaced at once. */
static thread_t *
mm_json_thread (mm_session_t *session, JsonObject *object, const char *team_id, GHashTable *ids)
{
    JsonNode *node = json_object_get_member (object, "post");
    JsonObject *root = node != NULL && JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
    const char *id = mm_json_string (object, "id");
    post_t *post = root != NULL ? mm_json_post (root) : NULL;
    const char *author;
    JsonArray *people;
    thread_t *thread;

    if (id == NULL || *id == '\0' || post == NULL || post->channel_id == NULL || post->deleted
        || strcmp (post->id, id) != 0)
    {
        if (post != NULL)
            post_free (post);
        return NULL;
    }
    thread = thread_new (id);
    mm_post_saved (session, post);
    thread->root = post;
    thread->team_id = g_strdup (team_id);
    thread->replies = CLAMP (mm_json_integer (object, "reply_count"), 0, THREADS_COUNT);
    thread->last_reply_ms = MAX (post->time_ms, mm_json_integer (object, "last_reply_at"));
    thread->viewed_ms = MAX (0, mm_json_integer (object, "last_viewed_at"));
    thread->unread = CLAMP (mm_json_integer (object, "unread_replies"), 0, THREADS_COUNT);
    thread->mentions = CLAMP (mm_json_integer (object, "unread_mentions"), 0, THREADS_COUNT);

    node = json_object_get_member (object, "participants");
    people = node != NULL && JSON_NODE_HOLDS_ARRAY (node) ? json_node_get_array (node) : NULL;
    for (guint i = 0; people != NULL && i < json_array_get_length (people); i++)
    {
        JsonNode *each = json_array_get_element (people, i);
        JsonObject *person = JSON_NODE_HOLDS_OBJECT (each) ? json_node_get_object (each) : NULL;
        const char *person_id = person != NULL ? mm_json_string (person, "id") : NULL;
        const char *name = person != NULL ? mm_json_string (person, "username") : NULL;

        if (person_id == NULL || *person_id == '\0')
            continue;
        if (name != NULL && *name != '\0' && !g_hash_table_contains (session->users, person_id))
            mm_remember_person (session, person_id, person);
        g_ptr_array_add (thread->people, g_strdup (person_id));
    }
    for (guint i = 0; i < thread->people->len; i++)
        if (!g_hash_table_contains (session->users, g_ptr_array_index (thread->people, i)))
            g_hash_table_add (ids, g_strdup (g_ptr_array_index (thread->people, i)));
    author = g_hash_table_lookup (session->users, post->user_id);
    if (author != NULL)
        (void) post_set_author (post, author);
    else
        g_hash_table_add (ids, g_strdup (post->user_id));
    return thread;
}

/* --------------------------------------------------------------------------------------------- */
/* Take a thread, in place of the one that is there */
static void
mm_put_thread (mm_session_t *session, thread_t *thread)
{
    guint index;

    if (mm_find_thread (session, thread->id, &index) != NULL)
        g_ptr_array_remove_index (session->threads, index);
    thread->listed = session->threads_asked;
    g_ptr_array_add (session->threads, thread);
    g_ptr_array_sort (session->threads, mm_thread_newer);
}

/* --------------------------------------------------------------------------------------------- */
/* A thread, or all those of a channel, changed here or by an event: a list asked for before that
   has nothing to tell of it. */
static void
mm_touch_thread (mm_session_t *session, const char *id)
{
    if (id != NULL)
        g_hash_table_add (session->threads_touched, g_strdup (id));
}

/* --------------------------------------------------------------------------------------------- */
static void
mm_queue_threads_page (mm_session_t *session, const char *team, const char *before, guint page)
{
    g_autofree char *part = mm_url_part (team);
    g_autofree char *id = before != NULL ? mm_url_part (before) : NULL;
    mm_job_t *job = mm_queue (session, MM_THREADS,
                              g_strdup_printf ("/users/me/teams/%s/threads?extended=true&deleted=false"
                                               "&per_page=%d%s%s", part, THREADS_PAGE,
                                               id != NULL ? "&before=" : "", id != NULL ? id : ""),
                              NULL, FALSE);

    job->team_id = g_strdup (team);
    job->search = session->threads_asked;
    job->page = page;
    job->post_id = g_strdup (before);
}

/* --------------------------------------------------------------------------------------------- */
static void
mm_queue_threads (mm_session_t *session)
{
    GHashTableIter iter;
    gpointer team;

    // Asked for again, the answers on their way are old ones.
    session->threads_asked++;
    session->threads_teams = g_hash_table_size (session->teams);
    session->threads_whole = TRUE;
    g_hash_table_remove_all (session->threads_touched);
    g_hash_table_iter_init (&iter, session->teams);
    while (g_hash_table_iter_next (&iter, &team, NULL))
        mm_queue_threads_page (session, team, NULL, 0);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_load_threads (mm_session_t *session)
{
    if (!session->ready || !mm_available (session))
        return;
    if (!session->threads_known)
        mm_queue (session, MM_CONFIG, g_strdup ("/config/client?format=old"), NULL, FALSE);
    else
    {
        if (session->threads_on)
            mm_queue_threads (session);
        mm_scheduled_load (session);
    }
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_threads_config (mm_session_t *session, JsonObject *object)
{
    const char *setting = mm_json_string (object, "CollapsedThreads");

    session->threads_known = TRUE;
    mm_scheduled_config (session, object);
    session->threads_on = setting != NULL && *setting != '\0' && strcmp (setting, "disabled") != 0;
    if (session->threads_on)
    {
        mm_queue_threads (session);
        session->notify (MM_THREADS_CHANGED, NULL, session->notify_data);
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_threads_list (mm_session_t *session, const mm_job_t *job, JsonObject *object)
{
    JsonNode *node = json_object_get_member (object, "threads");
    JsonArray *array = node != NULL && JSON_NODE_HOLDS_ARRAY (node) ? json_node_get_array (node) : NULL;
    g_autoptr (GHashTable) ids = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
    const char *last = NULL;
    const guint count = array != NULL ? json_array_get_length (array) : 0;

    if (array == NULL && (node == NULL || !JSON_NODE_HOLDS_NULL (node)))
        return FALSE;
    if (job->search != session->threads_asked)
        return TRUE;
    for (guint i = 0; i < count; i++)
    {
        JsonNode *each = json_array_get_element (array, i);
        JsonObject *item = JSON_NODE_HOLDS_OBJECT (each) ? json_node_get_object (each) : NULL;
        const char *id = item != NULL ? mm_json_string (item, "id") : NULL;
        thread_t *thread;

        if (id == NULL)
            continue;
        last = id;
        if (g_hash_table_contains (session->threads_touched, id))
            continue;
        thread = mm_json_thread (session, item, job->team_id, ids);
        if (thread != NULL && g_hash_table_contains (session->threads_touched, thread->root->channel_id))
            g_clear_pointer (&thread, thread_free);
        if (thread != NULL)
            mm_put_thread (session, thread);
    }
    if (count >= THREADS_PAGE && last != NULL && job->page + 1 < THREADS_PAGES
        && g_strcmp0 (last, job->post_id) != 0)
        mm_queue_threads_page (session, job->team_id, last, job->page + 1);
    else
    {
        // Not all of them came: those that did not may be followed still.
        if (count >= THREADS_PAGE)
            session->threads_whole = FALSE;
        if (--session->threads_teams == 0 && session->threads_whole)
            for (guint i = session->threads->len; i > 0; i--)
            {
                const thread_t *thread = g_ptr_array_index (session->threads, i - 1);

                if (thread->listed != session->threads_asked
                    && !g_hash_table_contains (session->threads_touched, thread->id))
                    g_ptr_array_remove_index (session->threads, i - 1);
            }
    }
    mm_queue_users (session, ids);
    session->notify (MM_THREADS_CHANGED, NULL, session->notify_data);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
/* thread_updated, thread_read_changed and thread_follow_changed. FALSE for another event */
gboolean
mm_ws_thread (mm_session_t *session, const char *event, JsonObject *root, JsonObject *data)
{
    const gboolean updated = strcmp (event, "thread_updated") == 0;
    const gboolean read = strcmp (event, "thread_read_changed") == 0;
    const gboolean follow = strcmp (event, "thread_follow_changed") == 0;
    JsonNode *node = json_object_get_member (root, "broadcast");
    JsonObject *broadcast = node != NULL && JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
    const char *team = broadcast != NULL ? mm_json_string (broadcast, "team_id") : NULL;
    const char *id = mm_json_string (data, "thread_id");
    guint index;
    thread_t *thread;

    if (!updated && !read && !follow)
        return FALSE;
    if (!session->threads_on)
        return TRUE;
    mm_touch_thread (session, id);

    if (updated)
    {
        g_autoptr (GHashTable) ids = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
        g_autoptr (JsonParser) parser = json_parser_new ();
        const char *text = mm_json_string (data, "thread");
        JsonNode *top = text != NULL && json_parser_load_from_data (parser, text, -1, NULL)
            ? json_parser_get_root (parser) : NULL;
        JsonObject *object = top != NULL && JSON_NODE_HOLDS_OBJECT (top) ? json_node_get_object (top) : NULL;

        thread = object != NULL ? mm_json_thread (session, object, team, ids) : NULL;
        if (thread == NULL)
            return TRUE;
        mm_touch_thread (session, thread->id);
        mm_put_thread (session, thread);
        mm_queue_users (session, ids);
        mm_start_next (session);
    }
    else if (read)
    {
        // With no thread all those of a team or of a channel are read.
        if (id == NULL || *id == '\0')
        {
            mm_session_load_threads (session);
            return TRUE;
        }
        thread = mm_find_thread (session, id, NULL);
        if (thread == NULL)
            return TRUE;
        if (mm_json_integer (data, "timestamp") > 0)
            thread->viewed_ms = mm_json_integer (data, "timestamp");
        thread->unread = CLAMP (mm_json_integer (data, "unread_replies"), 0, THREADS_COUNT);
        thread->mentions = CLAMP (mm_json_integer (data, "unread_mentions"), 0, THREADS_COUNT);
    }
    else
    {
        JsonNode *state = json_object_get_member (data, "state");

        if (state != NULL && json_node_get_value_type (state) == G_TYPE_BOOLEAN && json_node_get_boolean (state))
        {
            if (mm_find_thread (session, id, NULL) == NULL)
                mm_session_load_threads (session);
            return TRUE;
        }
        if (mm_find_thread (session, id, &index) == NULL)
            return TRUE;
        g_ptr_array_remove_index (session->threads, index);
    }
    session->notify (MM_THREADS_CHANGED, NULL, session->notify_data);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
/* A request about a thread needs a team; any one will do for a direct message. */
static char *
mm_thread_path (const mm_session_t *session, const char *team_id, const char *id, const char *rest)
{
    GHashTableIter iter;
    gpointer team = (gpointer) team_id;
    g_autofree char *team_part = NULL;
    g_autofree char *part = mm_url_part (id);

    g_hash_table_iter_init (&iter, session->teams);
    if ((team_id == NULL || *team_id == '\0') && !g_hash_table_iter_next (&iter, &team, NULL))
        return NULL;
    team_part = mm_url_part (team);
    return g_strdup_printf ("/users/me/teams/%s/threads/%s%s", team_part, part, rest);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_read_thread (mm_session_t *session, const char *id, gint64 until_ms, gboolean again)
{
    thread_t *thread = mm_find_thread (session, id, NULL);
    const gint64 *asked = g_hash_table_lookup (session->threads_read, id);
    g_autofree char *rest = NULL;
    char *path;
    mm_job_t *job;

    // The one marked unread stays so while it is open.
    if (g_strcmp0 (session->thread_kept_unread, id) == 0)
        return;
    // Not back to a reply before those read on another device
    if (thread == NULL || (thread->unread == 0 && thread->mentions == 0) || until_ms <= thread->viewed_ms
        || !mm_available (session))
        return;
    // What the server refused once it is not asked for again and again.
    if (!again && asked != NULL && *asked >= until_ms)
        return;
    rest = g_strdup_printf ("/read/%" G_GINT64_FORMAT, until_ms);
    path = mm_thread_path (session, thread->team_id, id, rest);
    if (path == NULL)
        return;
    g_hash_table_replace (session->threads_read, g_strdup (id), g_memdup2 (&until_ms, sizeof (until_ms)));
    thread->viewed_ms = until_ms;
    // With replies after these the server tells how many are left.
    if (until_ms >= thread->last_reply_ms)
        thread->unread = thread->mentions = 0;
    mm_touch_thread (session, id);
    job = mm_queue (session, MM_THREAD_READ, path, NULL, FALSE);
    job->post_id = g_strdup (id);
    session->notify (MM_THREADS_CHANGED, NULL, session->notify_data);
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
/* The answer to it is the thread with what is left. */
void
mm_thread_was_read (mm_session_t *session, const mm_job_t *job, JsonObject *object)
{
    thread_t *thread = mm_find_thread (session, job->post_id, NULL);

    if (thread == NULL || g_strcmp0 (mm_json_string (object, "id"), thread->id) != 0
        || !json_object_has_member (object, "unread_replies")
        || mm_json_integer (object, "last_reply_at") != thread->last_reply_ms)
        return;
    thread->unread = CLAMP (mm_json_integer (object, "unread_replies"), 0, THREADS_COUNT);
    thread->mentions = CLAMP (mm_json_integer (object, "unread_mentions"), 0, THREADS_COUNT);
    session->notify (MM_THREADS_CHANGED, NULL, session->notify_data);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_forget_threads (mm_session_t *session, const char *channel_id, const char *post_id)
{
    gboolean changed = FALSE;

    mm_touch_thread (session, channel_id);
    mm_touch_thread (session, post_id);
    for (guint i = session->threads->len; i > 0; i--)
    {
        const thread_t *thread = g_ptr_array_index (session->threads, i - 1);

        if ((channel_id != NULL && g_strcmp0 (thread->root->channel_id, channel_id) == 0)
            || (post_id != NULL && strcmp (thread->id, post_id) == 0))
        {
            g_ptr_array_remove_index (session->threads, i - 1);
            changed = TRUE;
        }
    }
    if (changed)
        session->notify (MM_THREADS_CHANGED, NULL, session->notify_data);
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_thread_unread (mm_session_t *session, const char *id, const post_t *post)
{
    thread_t *thread = mm_find_thread (session, id, NULL);
    g_autofree char *rest = NULL;
    g_autofree char *post_part = NULL;
    const channel_t *channel;
    char *path;
    mm_job_t *job;
    gint64 unread = 0;

    if (thread == NULL || post == NULL || post->id == NULL || post->ephemeral
        || post->delivery != POST_DELIVERED || !session->ready || !mm_available (session))
        return FALSE;
    post_part = mm_url_part (post->id);
    rest = g_strdup_printf ("/set_unread/%s", post_part);
    path = mm_thread_path (session, thread->team_id, id, rest);
    if (path == NULL)
        return FALSE;
    // At once, as the server will tell: the replies of the others from this one on
    channel = mm_find_channel (session, post->channel_id);
    for (guint i = 0; channel != NULL && i < channel->posts->len; i++)
    {
        const post_t *other = g_ptr_array_index (channel->posts, i);

        if (g_strcmp0 (other->root_id, id) == 0 && other->time_ms >= post->time_ms && !other->ephemeral
            && !other->deleted && g_strcmp0 (other->user_id, session->me) != 0)
            unread++;
    }
    thread->unread = CLAMP (unread, 1, THREADS_COUNT);
    thread->viewed_ms = post->time_ms - 1;
    g_hash_table_remove (session->threads_read, id);
    g_free (session->thread_kept_unread);
    session->thread_kept_unread = g_strdup (id);
    mm_touch_thread (session, id);
    job = mm_queue (session, MM_THREAD_UNREAD, path, g_strdup ("{}"), FALSE);
    job->post_id = g_strdup (id);
    job->page = ++session->thread_unread_asked;
    session->notify (MM_THREADS_CHANGED, NULL, session->notify_data);
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_thread_opened (mm_session_t *session)
{
    g_clear_pointer (&session->thread_kept_unread, g_free);
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_follow (mm_session_t *session, const channel_t *channel, const char *id, gboolean follow)
{
    guint index;
    char *path;

    if (!session->ready || !mm_available (session) || !session->threads_on)
        return FALSE;
    path = mm_thread_path (session, channel->team_id, id, "/following");
    if (path == NULL)
        return FALSE;
    mm_touch_thread (session, id);
    (void) mm_queue (session, follow ? MM_FOLLOW : MM_UNFOLLOW, path, NULL, FALSE);
    if (!follow && mm_find_thread (session, id, &index) != NULL)
        g_ptr_array_remove_index (session->threads, index);
    session->notify (MM_THREADS_CHANGED, NULL, session->notify_data);
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
const GPtrArray *
mm_session_threads (const mm_session_t *session)
{
    return session->threads_on ? session->threads : NULL;
}

/* --------------------------------------------------------------------------------------------- */
const char *
mm_session_person (const mm_session_t *session, const char *id)
{
    return g_hash_table_lookup (session->users, id);
}

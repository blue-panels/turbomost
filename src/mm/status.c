/* turbomost: the Mattermost session: who is here and who is typing. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/mm/private.h"

#define STATUSES_PAGE 200      // people asked about at once
#define STATUSES_PAGES 5       // of the members of a channel, however many there are
#define STATUSES_SECONDS 55    // not asked for sooner again
#define TYPING_SECONDS 5       // one is typing for so long after being told of, as in Mattermost

static const char *const status_names[] = {
    [PERSON_ONLINE] = "online", [PERSON_AWAY] = "away", [PERSON_DND] = "dnd", [PERSON_OFFLINE] = "offline",
};

/* --------------------------------------------------------------------------------------------- */
static person_status_t
mm_status_by_name (const char *name)
{
    // Out of the office is away for long.
    if (g_strcmp0 (name, "ooo") == 0)
        return PERSON_AWAY;
    for (guint i = PERSON_ONLINE; i < G_N_ELEMENTS (status_names); i++)
        if (g_strcmp0 (name, status_names[i]) == 0)
            return (person_status_t) i;
    return PERSON_UNKNOWN;
}

/* --------------------------------------------------------------------------------------------- */
person_status_t
mm_session_person_status (const mm_session_t *session, const char *id)
{
    gconstpointer status;

    // A bot is not here or away.
    if (id == NULL || g_hash_table_contains (session->bots, id))
        return PERSON_UNKNOWN;
    status = g_hash_table_lookup (session->statuses, id);
    return (person_status_t) GPOINTER_TO_INT (status);
}

/* --------------------------------------------------------------------------------------------- */
person_status_t
mm_session_own_status (const mm_session_t *session)
{
    return mm_session_person_status (session, session->me);
}

/* --------------------------------------------------------------------------------------------- */
static void
mm_queue_statuses (mm_session_t *session, GPtrArray *ids, channel_t *members)
{
    if (ids->len != 0)
    {
        mm_job_t *job = mm_queue (session, MM_STATUSES, g_strdup ("/users/status/ids"), mm_json_ids_body (ids), FALSE);

        job->channel = members;
        job->page = session->presence_gen;
        job->search = session->own_told;
    }
    g_ptr_array_set_size (ids, 0);
}

/* --------------------------------------------------------------------------------------------- */
/* Whether they are asked for and not answered: those of the members of a channel, or of the people
   written to for NULL. What was asked before a break does not count. */
static gboolean
mm_statuses_wait (const mm_session_t *session, const channel_t *members)
{
    if (session->active != NULL && !session->statuses_answered && session->active->operation == MM_STATUSES
        && session->active->channel == members
        && session->active->page == session->presence_gen)
        return TRUE;
    for (const GList *l = session->queue.head; l != NULL; l = l->next)
    {
        const mm_job_t *job = l->data;

        if (job->operation == MM_STATUSES && job->channel == members && job->page == session->presence_gen)
            return TRUE;
    }
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_load_member_statuses (mm_session_t *session, channel_t *channel)
{
    g_autoptr (GPtrArray) ids = g_ptr_array_new ();
    const guint len = channel->members != NULL ? channel->members->len : 0;
    const guint count = MIN (len, STATUSES_PAGE * STATUSES_PAGES);

    if (count == 0 || !session->ready || !mm_available (session) || mm_statuses_wait (session, channel))
        return;
    // Of a great many each time the next ones
    if (count == len)
        channel->members_from = 0;
    for (guint i = 0; i < count; i++)
    {
        g_ptr_array_add (ids, ((const member_t *) g_ptr_array_index (channel->members,
                                                                     (channel->members_from + i) % len))->id);
        if (ids->len == STATUSES_PAGE)
            mm_queue_statuses (session, ids, channel);
    }
    channel->members_from = (channel->members_from + count) % len;
    mm_queue_statuses (session, ids, channel);
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_load_statuses (mm_session_t *session, gboolean now)
{
    g_autoptr (GPtrArray) ids = g_ptr_array_new ();
    const gint64 time = g_get_monotonic_time ();

    if (!session->ready || !mm_available (session) || session->me == NULL
        || (!now && session->statuses_at != 0 && time - session->statuses_at < STATUSES_SECONDS * G_USEC_PER_SEC))
        return FALSE;
    if (mm_statuses_wait (session, NULL))
    {
        // Once more after the answer: there may be someone new.
        if (now)
            session->statuses_at = 0;
        return FALSE;
    }
    session->statuses_at = time;

    g_ptr_array_add (ids, session->me);
    for (guint i = 0; i < session->channels->len; i++)
    {
        const channel_t *channel = g_ptr_array_index (session->channels, i);

        if (channel->type != 'D' || channel->peer_id == NULL || g_strcmp0 (channel->peer_id, session->me) == 0)
            continue;
        g_ptr_array_add (ids, channel->peer_id);
        if (ids->len == STATUSES_PAGE)
            mm_queue_statuses (session, ids, NULL);
    }
    mm_queue_statuses (session, ids, NULL);
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
static gboolean
mm_take_status (mm_session_t *session, const char *id, const char *name)
{
    const person_status_t status = mm_status_by_name (name);
    gconstpointer known;

    if (id == NULL || *id == '\0' || status == PERSON_UNKNOWN)
        return FALSE;
    known = g_hash_table_lookup (session->statuses, id);
    if (GPOINTER_TO_INT (known) == (int) status)
        return FALSE;
    g_hash_table_replace (session->statuses, g_strdup (id), GINT_TO_POINTER ((int) status));
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_statuses_list (mm_session_t *session, const mm_job_t *job, JsonArray *array)
{
    gboolean changed = FALSE;

    // From before a break
    if (job->page != session->presence_gen)
        return TRUE;

    for (guint i = 0; i < json_array_get_length (array); i++)
    {
        JsonNode *node = json_array_get_element (array, i);
        JsonObject *object = JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;

        // The own one told of by an event since is newer than this.
        if (object != NULL
            && !(job->search != session->own_told && g_strcmp0 (mm_json_string (object, "user_id"), session->me) == 0))
            changed |= mm_take_status (session, mm_json_string (object, "user_id"), mm_json_string (object, "status"));
    }
    if (changed)
        session->notify (MM_STATUSES_CHANGED, NULL, session->notify_data);
    if (session->statuses_at == 0 && job->channel == NULL)
    {
        // The request answered is the active one still.
        session->statuses_answered = TRUE;
        (void) mm_session_load_statuses (session, FALSE);
        session->statuses_answered = FALSE;
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_status_set (mm_session_t *session, const mm_job_t *job, JsonObject *object)
{
    // An answer from before a break, or older than an event about it, is not the status now.
    if (job->page != session->presence_gen || job->search != session->own_told)
        return TRUE;
    session->own_told++;
    if (mm_take_status (session, mm_json_string (object, "user_id"), mm_json_string (object, "status")))
        session->notify (MM_STATUSES_CHANGED, NULL, session->notify_data);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
/* With the connection lost nothing is known of them: no sign is better than an old one, and an old
   "do not disturb" would keep the notifications away. */
void
mm_presence_lost (mm_session_t *session)
{
    const gboolean known = g_hash_table_size (session->statuses) != 0;
    const gboolean typing = session->typing->len != 0;

    g_hash_table_remove_all (session->statuses);
    // What is on its way is from before.
    session->presence_gen++;
    g_ptr_array_set_size (session->typing, 0);
    g_clear_pointer (&session->typed_in, g_free);
    session->statuses_at = 0;
    if (known)
        session->notify (MM_STATUSES_CHANGED, NULL, session->notify_data);
    if (typing)
        session->notify (MM_TYPING, NULL, session->notify_data);
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_set_status (mm_session_t *session, person_status_t status)
{
    g_autofree char *me = NULL;
    mm_job_t *job;

    if (!session->ready || !mm_available (session) || status == PERSON_UNKNOWN)
        return FALSE;
    me = mm_url_part (session->me);
    job = mm_queue (session, MM_SET_STATUS, g_strdup_printf ("/users/%s/status", me),
                    mm_json_status_body (session->me, status_names[status]), FALSE);
    job->page = session->presence_gen;
    job->search = session->own_told;
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
static void
mm_typing_free (gpointer data)
{
    mm_typing_t *typing = data;

    g_free (typing->channel_id);
    g_free (typing->root_id);
    g_free (typing->user_id);
    g_free (typing);
}

/* --------------------------------------------------------------------------------------------- */
GPtrArray *
mm_typing_new (void)
{
    return g_ptr_array_new_with_free_func (mm_typing_free);
}

/* --------------------------------------------------------------------------------------------- */
/* No one is typing a message that has come, in its channel or thread. With no user all those whose
   time is over go. */
gboolean
mm_typing_over (mm_session_t *session, const char *channel_id, const char *root_id, const char *user_id)
{
    const gint64 now = g_get_monotonic_time ();
    gboolean changed = FALSE;

    for (guint i = session->typing->len; i > 0; i--)
    {
        const mm_typing_t *typing = g_ptr_array_index (session->typing, i - 1);

        if (typing->until <= now
            || (user_id != NULL && strcmp (typing->user_id, user_id) == 0
                && g_strcmp0 (typing->channel_id, channel_id) == 0 && g_strcmp0 (typing->root_id, root_id) == 0))
        {
            g_ptr_array_remove_index (session->typing, i - 1);
            changed = TRUE;
        }
    }
    return changed;
}

/* --------------------------------------------------------------------------------------------- */
/* status_change, of the user alone, and typing. FALSE for another event */
gboolean
mm_ws_presence (mm_session_t *session, const char *event, JsonObject *root, JsonObject *data)
{
    const char *user_id = mm_json_string (data, "user_id");
    JsonNode *node = json_object_get_member (root, "broadcast");
    JsonObject *broadcast = node != NULL && JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
    const char *channel_id, *root_id;
    mm_typing_t *typing = NULL;

    if (strcmp (event, "status_change") == 0)
    {
        if (g_strcmp0 (user_id, session->me) == 0)
            session->own_told++;
        if (mm_take_status (session, user_id, mm_json_string (data, "status")))
            session->notify (MM_STATUSES_CHANGED, NULL, session->notify_data);
        return TRUE;
    }
    if (strcmp (event, "typing") != 0)
        return FALSE;
    channel_id = broadcast != NULL ? mm_json_string (broadcast, "channel_id") : NULL;
    root_id = mm_json_string (data, "parent_id");
    if (root_id != NULL && *root_id == '\0')
        root_id = NULL;
    if (user_id == NULL || *user_id == '\0' || g_strcmp0 (user_id, session->me) == 0 || channel_id == NULL
        || mm_find_channel (session, channel_id) == NULL)
        return TRUE;
    (void) mm_typing_over (session, NULL, NULL, NULL);
    for (guint i = 0; i < session->typing->len && typing == NULL; i++)
    {
        mm_typing_t *each = g_ptr_array_index (session->typing, i);

        if (strcmp (each->user_id, user_id) == 0 && strcmp (each->channel_id, channel_id) == 0
            && g_strcmp0 (each->root_id, root_id) == 0)
            typing = each;
    }
    if (typing == NULL)
    {
        typing = g_new0 (mm_typing_t, 1);
        typing->channel_id = g_strdup (channel_id);
        typing->user_id = g_strdup (user_id);
        typing->root_id = g_strdup (root_id);
        g_ptr_array_add (session->typing, typing);
        // Asked for once and not with each of the events
        if (!g_hash_table_contains (session->users, user_id)
            && g_hash_table_add (session->asked_users, g_strdup (user_id)))
        {
            g_autoptr (GHashTable) ids = g_hash_table_new (g_str_hash, g_str_equal);

            g_hash_table_add (ids, (gpointer) user_id);
            mm_queue_users (session, ids);
            mm_start_next (session);
        }
    }
    typing->until = g_get_monotonic_time () + TYPING_SECONDS * G_USEC_PER_SEC;
    session->notify (MM_TYPING, NULL, session->notify_data);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
GPtrArray *
mm_session_typing (mm_session_t *session, const channel_t *channel, const char *root_id)
{
    GPtrArray *names = g_ptr_array_new ();

    (void) mm_typing_over (session, NULL, NULL, NULL);
    for (guint i = 0; channel != NULL && i < session->typing->len; i++)
    {
        const mm_typing_t *typing = g_ptr_array_index (session->typing, i);
        const char *name = g_hash_table_lookup (session->users, typing->user_id);

        if (name != NULL && g_strcmp0 (typing->channel_id, channel->id) == 0
            && g_strcmp0 (typing->root_id, root_id) == 0)
            g_ptr_array_add (names, (gpointer) name);
    }
    return names;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_anyone_typing (mm_session_t *session)
{
    (void) mm_typing_over (session, NULL, NULL, NULL);
    return session->typing->len != 0;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_send_typing (mm_session_t *session, const channel_t *channel, const char *root_id)
{
    const gint64 now = g_get_monotonic_time ();
    g_autofree char *place = NULL;
    g_autofree char *text = NULL;

    if (!session->ws_online || channel == NULL || channel->id == NULL)
        return;
    place = g_strdup_printf ("%s %s", channel->id, root_id != NULL ? root_id : "");
    // Those who see it keep it for as long.
    if (g_strcmp0 (place, session->typed_in) == 0 && now - session->typed_at < TYPING_SECONDS * G_USEC_PER_SEC)
        return;
    g_free (session->typed_in);
    session->typed_in = g_steal_pointer (&place);
    session->typed_at = now;
    // The first number is that of signing in.
    text = mm_json_ws_typing (++session->ws_seq + 1, channel->id, root_id);
    ws_worker_send (session->ws, text);
}

/* --------------------------------------------------------------------------------------------- */
/* Sent, a message is not being typed: what waits to tell so is late, and the next one is told of
   at once. */
void
mm_typed (mm_session_t *session)
{
    g_clear_pointer (&session->typed_in, g_free);
    ws_worker_send (session->ws, NULL);
}

/* turbomost: the Mattermost session: channels, people and teams. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/mm/private.h"

/* --------------------------------------------------------------------------------------------- */
void
mm_queue_users (mm_session_t *session, GHashTable *ids)
{
    GHashTableIter iter;
    gpointer id;
    JsonBuilder *builder;
    JsonGenerator *generator;
    JsonNode *root;
    char *body;

    if (g_hash_table_size (ids) == 0)
        return;

    builder = json_builder_new ();
    json_builder_begin_array (builder);
    g_hash_table_iter_init (&iter, ids);
    while (g_hash_table_iter_next (&iter, &id, NULL))
        json_builder_add_string_value (builder, id);
    json_builder_end_array (builder);

    root = json_builder_get_root (builder);
    generator = json_generator_new ();
    json_generator_set_root (generator, root);
    body = json_generator_to_data (generator, NULL);
    g_object_unref (generator);
    json_node_unref (root);
    g_object_unref (builder);

    mm_queue (session, MM_USERS, g_strdup ("/users/ids"), body, TRUE);
}

/* --------------------------------------------------------------------------------------------- */
/* "First L.", as people call each other; the handle for one with no first name */

static char *
mm_display_name (JsonObject *object)
{
    const char *first = mm_json_string (object, "first_name");
    const char *last = mm_json_string (object, "last_name");
    g_autofree char *given = g_strstrip (g_strdup (first != NULL ? first : ""));
    g_autofree char *family = g_strstrip (g_utf8_make_valid (last != NULL ? last : "", -1));
    GString *name;
    g_autofree char *line = NULL;

    if (*given == '\0')
    {
        const char *handle = mm_json_string (object, "username");

        return model_label (handle != NULL ? handle : "");
    }
    name = g_string_new (given);
    if (*family != '\0')
    {
        g_string_append_c (name, ' ');
        g_string_append_unichar (name, g_unichar_toupper (g_utf8_get_char (family)));
        g_string_append_c (name, '.');
    }
    line = g_string_free (name, FALSE);
    return model_label (line);
}

/* --------------------------------------------------------------------------------------------- */
/* "First Last (email)", what the server lets be seen of them; the handle for no name */

static char *
mm_whole_name (JsonObject *object)
{
    static const char *const parts[] = { "first_name", "last_name" };
    const char *email = mm_json_string (object, "email");
    const char *handle = mm_json_string (object, "username");
    GString *name = g_string_new (NULL);
    g_autofree char *line = NULL;

    for (guint i = 0; i < G_N_ELEMENTS (parts); i++)
    {
        g_autofree char *part = g_strstrip (g_strdup (mm_json_string (object, parts[i]) != NULL
                                                      ? mm_json_string (object, parts[i]) : ""));

        if (*part != '\0')
            g_string_append_printf (name, name->len != 0 ? " %s" : "%s", part);
    }
    if (name->len == 0)
        g_string_append (name, handle != NULL ? handle : "");
    if (email != NULL && *email != '\0')
        g_string_append_printf (name, " (%s)", email);
    line = g_string_free (name, FALSE);
    return model_label (line);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_remember_person (mm_session_t *session, const char *id, JsonObject *object)
{
    g_hash_table_replace (session->users, g_strdup (id), mm_display_name (object));
    g_hash_table_replace (session->full_names, g_strdup (id), mm_whole_name (object));
    {
        JsonNode *bot = json_object_get_member (object, "is_bot");

        if (bot != NULL && json_node_get_value_type (bot) == G_TYPE_BOOLEAN && json_node_get_boolean (bot))
            g_hash_table_add (session->bots, g_strdup (id));
    }
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_people (mm_session_t *session, JsonArray *array, gboolean teams)
{
    guint i;

    for (i = 0; i < json_array_get_length (array); i++)
    {
        JsonNode *node = json_array_get_element (array, i);
        JsonObject *object;
        const char *id, *name;

        if (!JSON_NODE_HOLDS_OBJECT (node))
            return FALSE;
        object = json_node_get_object (node);
        id = mm_json_string (object, "id");
        name = mm_json_string (object, teams ? "display_name" : "username");
        if (id == NULL || *id == '\0' || name == NULL || *name == '\0')
            return FALSE;

        if (teams)
        {
            g_autofree char *part = mm_url_part (id);
            mm_job_t *job;

            g_hash_table_replace (session->teams, g_strdup (id), model_label (name));
            if (mm_json_string (object, "name") != NULL)
                g_hash_table_replace (session->team_names, g_strdup (mm_json_string (object, "name")), g_strdup (id));
            job = mm_queue (session, MM_TEAM_CHANNELS,
                            g_strdup_printf ("/users/me/teams/%s/channels", part), NULL, FALSE);
            job->team_id = g_strdup (id);
            job->team = g_strdup (g_hash_table_lookup (session->teams, id));
            mm_queue (session, MM_MEMBERS,
                      g_strdup_printf ("/users/me/teams/%s/channels/members", part), NULL, FALSE);
        }
        else
            mm_remember_person (session, id, object);
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_refresh_names (mm_session_t *session)
{
    guint i;

    for (i = 0; i < session->channels->len; i++)
    {
        channel_t *channel = g_ptr_array_index (session->channels, i);
        const char *name;
        gboolean changed = FALSE;
        guint j;

        name = channel->peer_id != NULL
            ? g_hash_table_lookup (session->users, channel->peer_id) : NULL;
        if (name != NULL && g_strcmp0 (name, channel->name) != 0)
        {
            g_free (channel->name);
            channel->name = g_strdup (name);
        }
        name = channel->peer_id != NULL
            ? g_hash_table_lookup (session->full_names, channel->peer_id) : NULL;
        if (name != NULL && g_strcmp0 (name, channel->title) != 0)
        {
            g_free (channel->title);
            channel->title = g_strdup (name);
        }

        for (j = 0; j < channel->posts->len; j++)
        {
            post_t *post = g_ptr_array_index (channel->posts, j);

            name = post->user_id != NULL ? g_hash_table_lookup (session->users, post->user_id) : NULL;
            changed |= post_set_author (post, name);
            name = post->quote != NULL && !post->quote->named ? g_hash_table_lookup (session->users, post->quote->user_id) : NULL;
            if (name != NULL && g_strcmp0 (name, post->quote->author) != 0)
            {
                g_free (post->quote->author);
                post->quote->author = g_strdup (name);
                changed = TRUE;
            }
        }
        if (changed)
            session->notify (MM_POST, channel, session->notify_data);
    }
    for (i = 0; i < session->found->len; i++)
    {
        post_t *post = ((mm_found_t *) g_ptr_array_index (session->found, i))->post;
        const char *name = g_hash_table_lookup (session->users, post->user_id);

        (void) post_set_author (post, name);
    }
    for (i = 0; i < session->threads->len; i++)
    {
        post_t *post = ((const thread_t *) g_ptr_array_index (session->threads, i))->root;

        (void) post_set_author (post, g_hash_table_lookup (session->users, post->user_id));
    }
    if (session->threads->len != 0)
        session->notify (MM_THREADS_CHANGED, NULL, session->notify_data);
    if (session->found->len != 0)
        session->notify (MM_FOUND, NULL, session->notify_data);
    if (session->ready)
        session->notify (MM_CHANNELS, NULL, session->notify_data);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_add_channels (mm_session_t *session, const char *team_id, const char *team, GPtrArray *channels)
{
    g_autoptr (GHashTable) ids = g_hash_table_new (g_str_hash, g_str_equal);

    while (channels->len != 0)
    {
        channel_t *channel = g_ptr_array_steal_index (channels, 0);
        channel_t *known = mm_find_channel (session, channel->id);

        if (known != NULL)
        {
            // Asked for again after a break: messages may have come meanwhile.
            known->last_post_ms = MAX (known->last_post_ms, channel->last_post_ms);
            g_free (known->header);
            known->header = g_steal_pointer (&channel->header);
            // The address too, which another may have changed meanwhile
            g_free (known->handle);
            known->handle = g_steal_pointer (&channel->handle);
            channel_free (channel);
            continue;
        }
        channel->team = g_strdup (team);
        channel->team_id = g_strdup (team_id);
        if (channel->type == 'D')
        {
            g_auto (GStrv) peers = g_strsplit (channel->handle, "__", 2);

            if (peers[1] != NULL)
            {
                const char *peer = strcmp (peers[0], session->me) == 0 ? peers[1] : peers[0];

                channel->peer_id = g_strdup (peer);
                if (!g_hash_table_contains (session->users, peer))
                    g_hash_table_add (ids, channel->peer_id);
            }
        }
        g_ptr_array_add (session->channels, channel);
        session->version++;
    }

    mm_refresh_names (session);
    mm_queue_users (session, ids);
}

/* --------------------------------------------------------------------------------------------- */
/* Add one channel. It may be in the list already. */

channel_t *
mm_add_channel (mm_session_t *session, JsonObject *object)
{
    g_autoptr (GPtrArray) channels = g_ptr_array_new_with_free_func (channel_free);
    channel_t *channel = mm_json_channel (object);
    const char *team_id = mm_json_string (object, "team_id");
    const char *team;
    g_autofree char *id = NULL;

    if (channel == NULL)
        return NULL;
    id = g_strdup (channel->id);
    // Direct messages belong to no team and are shown in the first one.
    if ((team_id == NULL || *team_id == '\0') && session->channels->len != 0)
        team_id = ((const channel_t *) g_ptr_array_index (session->channels, 0))->team_id;
    team = team_id != NULL ? g_hash_table_lookup (session->teams, team_id) : NULL;
    g_ptr_array_add (channels, channel);
    mm_add_channels (session, team_id, team, channels);
    return mm_find_channel (session, id);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_drop_channel (mm_session_t *session, channel_t *channel)
{
    gboolean found = FALSE;
    guint index;

    mm_forget_threads (session, channel->id, NULL);
    if (!g_ptr_array_find (session->channels, channel, &index))
        return;

    g_ptr_array_add (session->left, g_ptr_array_steal_index (session->channels, index));
    channel->gone = TRUE;
    session->version++;
    if (session->selected == channel)
        session->selected = NULL;
    if (session->kept_unread == channel)
        session->kept_unread = NULL;
    for (guint i = session->found->len; i > 0; i--)
        if (((const mm_found_t *) g_ptr_array_index (session->found, i - 1))->channel == channel)
        {
            g_ptr_array_remove_index (session->found, i - 1);
            found = TRUE;
        }
    if (found)
        session->notify (MM_FOUND, NULL, session->notify_data);
    session->notify (MM_CHANNELS, NULL, session->notify_data);
}

/* --------------------------------------------------------------------------------------------- */
/* A request that is under way for a channel not in the list */

static mm_job_t *
mm_fetching (mm_session_t *session, const char *id)
{
    if (session->active != NULL && g_strcmp0 (session->active->channel_id, id) == 0
        && (session->active->operation == MM_MEMBER || session->active->operation == MM_CHANNEL))
        return session->active;
    for (GList *l = session->queue.head; l != NULL; l = l->next)
    {
        mm_job_t *job = l->data;

        if (g_strcmp0 (job->channel_id, id) == 0
            && (job->operation == MM_MEMBER || job->operation == MM_CHANNEL))
            return job;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */
/* Get a channel that the user is in, which is to be made sure of first: anyone may get a public
   one. */

void
mm_fetch_channel (mm_session_t *session, const char *id, gboolean open, gboolean announce,
                  const char *notice)
{
    channel_t *channel = mm_find_channel (session, id);
    mm_job_t *job;

    if (channel != NULL)
    {
        if (open)
            session->notify (MM_OPENED, channel, session->notify_data);
        return;
    }

    job = mm_fetching (session, id);
    if (job == NULL)
    {
        g_autofree char *part = mm_url_part (id);

        job = mm_queue (session, MM_MEMBER, g_strdup_printf ("/channels/%s/members/me", part), NULL,
                        FALSE);
        job->channel_id = g_strdup (id);
    }
    job->open |= open;
    job->announce |= announce;
    if (notice != NULL)
    {
        g_free (job->notice);
        job->notice = g_strdup (notice);
    }
}

/* --------------------------------------------------------------------------------------------- */
/* The channels that came and went while there was no connection */

void
mm_relist (mm_session_t *session, const char *team_id, const GPtrArray *channels)
{
    g_autoptr (GHashTable) ids = g_hash_table_new (g_str_hash, g_str_equal);

    for (guint i = 0; i < channels->len; i++)
    {
        const channel_t *channel = g_ptr_array_index ((GPtrArray *) channels, i);
        channel_t *known = mm_find_channel (session, channel->id);

        if (known != NULL)
            known->last_post_ms = MAX (known->last_post_ms, channel->last_post_ms);
        g_hash_table_add (ids, channel->id);
        mm_fetch_channel (session, channel->id, FALSE, FALSE, NULL);
    }
    for (guint i = session->channels->len; i > 0; i--)
    {
        channel_t *channel = g_ptr_array_index (session->channels, i - 1);

        if (g_strcmp0 (channel->team_id, team_id) == 0 && !g_hash_table_contains (ids, channel->id))
            mm_drop_channel (session, channel);
    }
}

/* --------------------------------------------------------------------------------------------- */
void
mm_choice_free (gpointer data)
{
    mm_choice_t *choice = data;

    g_free (choice->id);
    g_free (choice->label);
    g_free (choice);
}

/* --------------------------------------------------------------------------------------------- */
static char *
mm_full_name (JsonObject *object)
{
    static const char *const members[] = { "first_name", "last_name", "nickname" };
    GString *full = g_string_new (NULL);

    for (guint i = 0; i < G_N_ELEMENTS (members); i++)
    {
        const char *name = mm_json_string (object, members[i]);

        if (name != NULL && *name != '\0')
            g_string_append_printf (full, full->len == 0 ? i == 2 ? "(%s)" : "%s"
                                    : i == 2 ? " (%s)" : " %s", name);
    }
    return g_string_free (full, FALSE);
}

/* --------------------------------------------------------------------------------------------- */
static char *
mm_person_label (JsonObject *object)
{
    g_autofree char *full = mm_full_name (object);
    g_autofree char *line = g_strconcat (mm_json_string (object, "username"), *full != '\0' ? "  " : "",
                                         full, (char *) NULL);

    return model_label (line);
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_add_choices (mm_session_t *session, const mm_job_t *job, JsonArray *array)
{
    const gboolean people = job->operation == MM_FIND_PEOPLE;

    if (array == NULL)
        return FALSE;
    if (job->search != session->find)
        return TRUE;

    session->find_left--;
    if (session->find_first)
        g_ptr_array_set_size (session->choices, 0);
    session->find_first = FALSE;
    for (guint i = 0; i < json_array_get_length (array); i++)
    {
        JsonNode *node = json_array_get_element (array, i);
        JsonObject *object = JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
        const char *id = object != NULL ? mm_json_string (object, "id") : NULL;
        const char *handle = object != NULL ? mm_json_string (object, people ? "username" : "name") : NULL;
        mm_choice_t *choice;

        if (id == NULL || *id == '\0' || handle == NULL || mm_json_integer (object, "delete_at") != 0
            || (!people && g_strcmp0 (mm_json_string (object, "type"), "O") != 0))
            continue;

        choice = g_new0 (mm_choice_t, 1);
        choice->id = g_strdup (id);
        if (people)
        {
            choice->label = mm_person_label (object);
            mm_remember_person (session, id, object);
        }
        else
        {
            const char *display = mm_json_string (object, "display_name");
            g_autofree char *name = model_label (display != NULL && *display != '\0' ? display : handle);

            choice->label = g_hash_table_size (session->teams) > 1
                ? g_strdup_printf ("%s  (%s)", name, job->team) : g_strdup (name);
        }
        g_ptr_array_add (session->choices, choice);
    }
    session->notify (MM_CHOICES, NULL, session->notify_data);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
const GPtrArray *
mm_session_channels (const mm_session_t *session)
{
    return session->channels;
}

/* --------------------------------------------------------------------------------------------- */
GHashTable *
mm_session_teams (const mm_session_t *session)
{
    return session->teams;
}

/* --------------------------------------------------------------------------------------------- */
static mm_job_t *
mm_queue_find (mm_session_t *session, mm_operation_t operation, char *path, char *body)
{
    mm_job_t *job = mm_queue (session, operation, path, body, TRUE);

    job->search = session->find;
    session->find_left++;
    return job;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_find (mm_session_t *session, gboolean people, const char *term)
{
    GHashTableIter iter;
    gpointer team, name;

    session->find++;
    session->find_left = 0;
    session->find_first = TRUE;
    // Every letter typed is a search: those not begun are of no use.
    for (GList *l = session->queue.head; l != NULL;)
    {
        GList *next = l->next;

        if (mm_job_is_find (l->data))
        {
            mm_job_free (l->data);
            g_queue_delete_link (&session->queue, l);
        }
        l = next;
    }
    if (!mm_session_ready (session) || (people && *term == '\0'))
    {
        g_ptr_array_set_size (session->choices, 0);
        return;
    }

    if (people)
        (void) mm_queue_find (session, MM_FIND_PEOPLE, g_strdup ("/users/search"),
                              mm_json_term_body (term));
    g_hash_table_iter_init (&iter, session->teams);
    while (!people && g_hash_table_iter_next (&iter, &team, &name))
    {
        g_autofree char *id = mm_url_part (team);
        mm_job_t *job = *term != '\0'
            ? mm_queue_find (session, MM_FIND_CHANNELS,
                             g_strdup_printf ("/teams/%s/channels/search", id),
                             mm_json_term_body (term))
            : mm_queue_find (session, MM_FIND_CHANNELS,
                             g_strdup_printf ("/teams/%s/channels?page=0&per_page=100", id), NULL);

        job->team = g_strdup (name);
    }
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
const GPtrArray *
mm_session_choices (const mm_session_t *session, gboolean *busy)
{
    *busy = session->find_left != 0;
    return session->choices;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_join (mm_session_t *session, const char *channel_id)
{
    g_autofree char *id = mm_url_part (channel_id);
    mm_job_t *job;

    if (!mm_session_ready (session))
        session->notify (MM_CHANNEL_FAILED, NULL, session->notify_data);
    else if (mm_find_channel (session, channel_id) != NULL)
        mm_fetch_channel (session, channel_id, TRUE, FALSE, NULL);
    else
    {
        job = mm_queue (session, MM_JOIN, g_strdup_printf ("/channels/%s/members", id),
                        mm_json_member_body (session->me), FALSE);
        job->channel_id = g_strdup (channel_id);
        mm_start_next (session);
    }
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_direct (mm_session_t *session, const char *user_id)
{
    if (!mm_session_ready (session))
    {
        session->notify (MM_CHANNEL_FAILED, NULL, session->notify_data);
        return;
    }
    (void) mm_queue (session, MM_DIRECT, g_strdup ("/channels/direct"),
                     mm_json_direct_body (session->me, user_id), FALSE);
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
static gint
mm_member_order (gconstpointer a, gconstpointer b)
{
    const member_t *one = *(const member_t *const *) a;
    const member_t *other = *(const member_t *const *) b;
    g_autofree char *x = g_utf8_casefold (one->name, -1);
    g_autofree char *y = g_utf8_casefold (other->name, -1);

    return g_utf8_collate (x, y);
}

/* --------------------------------------------------------------------------------------------- */
static mm_job_t *
mm_queue_members (mm_session_t *session, channel_t *channel, guint page)
{
    g_autofree char *id = mm_url_part (channel->id);
    mm_job_t *job = mm_queue (session, MM_CHANNEL_USERS,
                              g_strdup_printf ("/users?in_channel=%s&page=%u&per_page=%d", id, page,
                                               MM_MEMBERS_PAGE),
                              NULL, page != 0);

    job->channel = channel;
    job->page = page;
    return job;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_add_members (mm_session_t *session, const mm_job_t *job, JsonArray *array)
{
    g_autoptr (GPtrArray) people = NULL;
    guint len;

    if (array == NULL)
        return FALSE;

    people = job->people != NULL ? g_ptr_array_ref (job->people)
        : g_ptr_array_new_with_free_func (member_free);
    len = json_array_get_length (array);
    for (guint i = 0; i < len; i++)
    {
        JsonNode *node = json_array_get_element (array, i);
        JsonObject *object = JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
        const char *id = object != NULL ? mm_json_string (object, "id") : NULL;
        const char *name = object != NULL ? mm_json_string (object, "username") : NULL;
        g_autofree char *full = NULL;

        if (id == NULL || *id == '\0' || name == NULL || *name == '\0'
            || mm_json_integer (object, "delete_at") != 0)
            continue;
        full = mm_full_name (object);
        g_ptr_array_add (people, member_new (id, name, full));
        ((member_t *) g_ptr_array_index (people, people->len - 1))->display = mm_display_name (object);
        mm_remember_person (session, id, object);
    }

    // A full page may have more behind it; the list shows once it is whole.
    if (len == MM_MEMBERS_PAGE && job->page + 1 < MM_MEMBERS_PAGES)
    {
        mm_job_t *next = mm_queue_members (session, job->channel, job->page + 1);

        next->people = g_steal_pointer (&people);
        return TRUE;
    }
    g_ptr_array_sort (people, mm_member_order);
    g_clear_pointer (&job->channel->members, g_ptr_array_unref);
    job->channel->members = g_steal_pointer (&people);
    session->notify (MM_PEOPLE, job->channel, session->notify_data);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
const GPtrArray *
mm_session_outsiders (mm_session_t *session, const channel_t *channel, const char *word)
{
    g_autofree char *of = NULL;

    if (channel == NULL || channel->id == NULL || channel->team_id == NULL || *channel->team_id == '\0'
        || word == NULL || *word == '\0' || !session->ready || !mm_available (session))
        return NULL;
    of = g_strdup_printf ("%s %s", channel->id, word);
    if (g_strcmp0 (of, session->outsiders_of) == 0)
        return session->outsiders;
    // One word at a time: the one typed after it is asked for when its answer has come.
    if (session->outsiders_of == NULL || session->outsiders != NULL)
    {
        g_autofree char *team = mm_url_part (channel->team_id);
        g_autofree char *id = mm_url_part (channel->id);
        g_autofree char *name = mm_url_part (word);
        mm_job_t *job = mm_queue (session, MM_OUTSIDERS,
                                  g_strdup_printf ("/users/autocomplete?team_id=%s&in_channel=%s&name=%s",
                                                   team, id, name), NULL, FALSE);

        job->notice = g_strdup (of);
        g_free (session->outsiders_of);
        session->outsiders_of = g_steal_pointer (&of);
        g_clear_pointer (&session->outsiders, g_ptr_array_unref);
        mm_start_next (session);
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_outsiders_came (mm_session_t *session, const mm_job_t *job, JsonObject *object)
{
    JsonArray *array = mm_json_array (object, "out_of_channel");
    GPtrArray *people = g_ptr_array_new_with_free_func (member_free);

    for (guint i = 0; array != NULL && i < json_array_get_length (array); i++)
    {
        JsonNode *node = json_array_get_element (array, i);
        JsonObject *user = JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
        const char *id = user != NULL ? mm_json_string (user, "id") : NULL;
        const char *name = user != NULL ? mm_json_string (user, "username") : NULL;
        g_autofree char *full = NULL;
        member_t *member;

        if (id == NULL || *id == '\0' || name == NULL || *name == '\0' || mm_json_integer (user, "delete_at") != 0)
            continue;
        full = mm_full_name (user);
        member = member_new (id, name, full);
        member->display = mm_display_name (user);
        g_ptr_array_add (people, member);
        mm_remember_person (session, id, user);
    }
    g_ptr_array_sort (people, mm_member_order);
    // An answer to a word typed before is of no use, but the word typed now may be asked for.
    if (g_strcmp0 (job->notice, session->outsiders_of) != 0)
    {
        g_ptr_array_unref (people);
        return TRUE;
    }
    g_clear_pointer (&session->outsiders, g_ptr_array_unref);
    session->outsiders = people;
    session->notify (MM_OUTSIDERS_CAME, NULL, session->notify_data);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_members_busy (const mm_session_t *session, const channel_t *channel)
{
    const mm_job_t *active = session->active;

    if (active != NULL && active->operation == MM_CHANNEL_USERS && active->channel == channel)
        return TRUE;
    for (const GList *l = session->queue.head; l != NULL; l = l->next)
    {
        const mm_job_t *job = l->data;

        if (job->operation == MM_CHANNEL_USERS && job->channel == channel)
            return TRUE;
    }
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_members (mm_session_t *session, channel_t *channel)
{
    if (channel == NULL || channel->id == NULL || channel->gone || !session->ready || session->stopped
        || mm_session_members_busy (session, channel))
        return;
    (void) mm_queue_members (session, channel, 0);
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
/* The part of the address. A name of other letters than Latin gets a random one. */

static char *
mm_channel_handle (const char *name)
{
    GString *handle = g_string_new (NULL);

    for (const char *p = name; *p != '\0'; p++)
        if (g_ascii_isalnum (*p))
            g_string_append_c (handle, g_ascii_tolower (*p));
        else if (handle->len != 0 && handle->str[handle->len - 1] != '-')
            g_string_append_c (handle, '-');
    while (handle->len != 0 && handle->str[handle->len - 1] == '-')
        g_string_truncate (handle, handle->len - 1);
    g_string_truncate (handle, MIN (handle->len, 64));
    if (handle->len < 2 || !g_str_is_ascii (name))
    {
        g_autofree char *uuid = g_uuid_string_random ();

        g_string_printf (handle, "channel-%.8s", uuid);
    }
    return g_string_free (handle, FALSE);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_create (mm_session_t *session, const char *team_id, const char *name,
                   gboolean private_channel)
{
    g_autofree char *handle = mm_channel_handle (name);

    if (!mm_session_ready (session))
    {
        session->notify (MM_CHANNEL_FAILED, NULL, session->notify_data);
        return;
    }
    (void) mm_queue (session, MM_CREATE, g_strdup ("/channels"),
                     mm_json_channel_body (team_id, handle, name, private_channel), FALSE);
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
void
mm_session_leave (mm_session_t *session, channel_t *channel)
{
    g_autofree char *id = mm_url_part (channel->id);
    g_autofree char *me = NULL;
    mm_job_t *job;

    if (!mm_session_ready (session))
    {
        session->notify (MM_CHANNEL_FAILED, NULL, session->notify_data);
        return;
    }
    me = mm_url_part (session->me);
    job = mm_queue (session, MM_LEAVE, g_strdup_printf ("/channels/%s/members/%s", id, me), NULL, FALSE);
    job->channel = channel;
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_set_header (mm_session_t *session, channel_t *channel, const char *header)
{
    g_autofree char *id = NULL;
    mm_job_t *job;

    if (channel == NULL || !session->ready || !mm_available (session))
        return FALSE;
    id = mm_url_part (channel->id);
    job = mm_queue (session, MM_HEADER, g_strdup_printf ("/channels/%s/patch", id),
                    mm_json_header_body (header), FALSE);
    job->channel = channel;
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
/* A channel as the server has it now, after a change; one not in the list is left */

void
mm_channel_updated (mm_session_t *session, JsonObject *object)
{
    const char *id = mm_json_string (object, "id");
    channel_t *channel = id != NULL ? mm_find_channel (session, id) : NULL;
    const char *handle = mm_json_string (object, "name");

    if (channel == NULL)
        return;
    g_free (channel->header);
    channel->header = mm_json_channel_header (object);
    // Its address changed: the links to it are the new ones.
    if (handle != NULL && *handle != '\0')
    {
        g_free (channel->handle);
        channel->handle = g_strdup (handle);
    }
    session->notify (MM_CHANNELS, NULL, session->notify_data);
}

/* --------------------------------------------------------------------------------------------- */
char *
mm_session_team_name (const mm_session_t *session, const char *team_id)
{
    GHashTableIter iter;
    gpointer name, id;

    g_hash_table_iter_init (&iter, session->team_names);
    while (g_hash_table_iter_next (&iter, &name, &id))
        if (team_id == NULL || g_strcmp0 (id, team_id) == 0)
            return g_strdup (name);
    return NULL;
}

/* turbomost: asynchronous Mattermost REST session. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <string.h>

#include "fuzzy.h"
#include "mm-api.h"
#include "mm-json.h"
#include "mm-session.h"
#include "net/http-worker.h"
#include "net/ws-worker.h"
#include "sound.h"

#define NOTICE_CHARS 298  // of a message shown whole in a notification

typedef enum
{
    MM_ME,
    MM_TEAMS,
    MM_TEAM_CHANNELS,
    MM_MEMBERS,
    MM_USERS,
    MM_POSTS,
    MM_BEFORE,
    MM_SYNC,
    MM_THREAD,
    MM_SEND,
    MM_EDIT,
    MM_DELETE,
    MM_VIEW,
    MM_SEARCH,
    MM_RELIST,         // the channels after a break of the connection
    MM_MEMBER,         // whether the user is in a channel
    MM_CHANNEL,
    MM_FIND_CHANNELS,
    MM_FIND_PEOPLE,
    MM_JOIN,
    MM_CREATE,
    MM_DIRECT,
    MM_LEAVE,
} mm_operation_t;

typedef struct
{
    mm_operation_t operation;
    char *path;
    char *body;
    char *team_id;
    char *post_id;
    char *channel_id;  // of a channel not in the list
    gboolean open;     // it when it is
    gboolean announce; // it for what was posted there
    char *notice;      // which is this
    char *edit_base;
    char *team;
    channel_t *channel;
    guint epoch;
    guint search;
    post_t *pending;
    // Posts that arrived while a view request was in flight.
    gint64 unread;
    gint64 mentions;
} mm_job_t;

/* A message whose files are being sent */
typedef struct
{
    channel_t *channel;
    post_t *post;
    GPtrArray *files;  // post_file_t
    GPtrArray *ids;    // of those on the server
} mm_upload_t;

/* Files have a lane of their own, for a long transfer not to hold the messages. */
typedef struct
{
    mm_upload_t *upload;  // NULL for a download
    char *file_id;
    char *path;
} mm_file_job_t;

struct mm_session_t
{
    char *host;
    char *token_file;
    const http_curl_t *curl;
    http_worker_t *worker;
    ws_worker_t *ws;
    const char *ws_status;
    gboolean ws_online;
    guint ws_epoch; // Counts WebSocket connections.
    GQueue queue;
    mm_job_t *active;
    GQueue file_queue;
    mm_file_job_t *file_active;
    guint64 file_serial;
    char *downloaded;
    guint64 serial;
    GPtrArray *channels;
    GPtrArray *trace;
    GPtrArray *found;
    guint search;        // the last search
    guint search_left;   // its requests to be answered
    GPtrArray *choices;  // mm_choice_t
    guint find;
    guint find_left;
    gboolean find_first; // The choices are those of the search before.
    GPtrArray *left;     // Channels left, which requests may still refer to.
    guint version;
    GHashTable *teams;
    GHashTable *users;
    char *me;
    channel_t *selected;
    gint64 retry_at;
    gboolean stopped;
    gboolean notifications;
    notify_t notify_rule;
    char *sound;
    gboolean ready;
    const char *status;
    mm_event_fn notify;
    void *notify_data;
};

static void mm_start_next (mm_session_t *session);
static void mm_start_file (mm_session_t *session);
static gboolean mm_available (mm_session_t *session);
static gboolean mm_merge_post (mm_session_t *session, channel_t *channel, post_t *post,
                               const char *edit_base);

/* --------------------------------------------------------------------------------------------- */

static const char *
mm_job_method (const mm_job_t *job)
{
    return job->operation == MM_EDIT ? "PUT" : job->operation == MM_DELETE || job->operation == MM_LEAVE
        ? "DELETE"
        : job->body != NULL ? "POST" : "GET";
}

/* --------------------------------------------------------------------------------------------- */

/* Repeating a write could duplicate a message, overwrite a newer edit or mark unseen posts read. */
static gboolean
mm_job_is_read (const mm_job_t *job)
{
    return job->operation != MM_SEND && job->operation != MM_EDIT && job->operation != MM_DELETE
        && job->operation != MM_VIEW && job->operation != MM_JOIN && job->operation != MM_CREATE
        && job->operation != MM_DIRECT && job->operation != MM_LEAVE;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
mm_job_is_find (const mm_job_t *job)
{
    return job->operation == MM_FIND_CHANNELS || job->operation == MM_FIND_PEOPLE;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
mm_job_is_of_channel (const mm_job_t *job)
{
    return job->operation == MM_JOIN || job->operation == MM_CREATE || job->operation == MM_DIRECT
        || job->operation == MM_LEAVE;
}

/* --------------------------------------------------------------------------------------------- */

/* A server may forbid this and allow the rest. */
static gboolean
mm_job_may_be_denied (const mm_job_t *job)
{
    return job->operation == MM_SEND || job->operation == MM_EDIT || job->operation == MM_DELETE
        || job->operation == MM_SEARCH || job->operation == MM_MEMBER || job->operation == MM_CHANNEL
        || mm_job_is_find (job) || mm_job_is_of_channel (job)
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

static void
mm_status (mm_session_t *session, const char *status)
{
    session->status = status;
    session->notify (MM_STATUS, NULL, session->notify_data);
}

/* --------------------------------------------------------------------------------------------- */

static void
mm_job_free (mm_job_t *job)
{
    g_free (job->path);
    g_free (job->body);
    g_free (job->team_id);
    g_free (job->post_id);
    g_free (job->channel_id);
    g_free (job->notice);
    g_free (job->edit_base);
    g_free (job->team);
    g_free (job);
}

/* --------------------------------------------------------------------------------------------- */

static mm_job_t *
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

static char *
mm_url_part (const char *value)
{
    return g_uri_escape_string (value, NULL, FALSE);
}

/* --------------------------------------------------------------------------------------------- */

static channel_t *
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
        session->notify (MM_FOUND, NULL, session->notify_data);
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
    if (job->upload != NULL)
    {
        job->upload->post->delivery = POST_FAILED;
        session->notify (MM_POST, job->upload->channel, session->notify_data);
    }
    mm_file_job_free (job);
}

/* --------------------------------------------------------------------------------------------- */

static void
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

static gboolean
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
            job = mm_queue (session, MM_TEAM_CHANNELS,
                            g_strdup_printf ("/users/me/teams/%s/channels", part), NULL, FALSE);
            job->team_id = g_strdup (id);
            job->team = g_strdup (g_hash_table_lookup (session->teams, id));
            mm_queue (session, MM_MEMBERS,
                      g_strdup_printf ("/users/me/teams/%s/channels/members", part), NULL, FALSE);
        }
        else
            g_hash_table_replace (session->users, g_strdup (id), model_label (name));
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static void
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

        for (j = 0; j < channel->posts->len; j++)
        {
            post_t *post = g_ptr_array_index (channel->posts, j);

            name = post->user_id != NULL ? g_hash_table_lookup (session->users, post->user_id) : NULL;
            if (name != NULL && g_strcmp0 (name, post->author) != 0)
            {
                g_free (post->author);
                post->author = g_strdup (name);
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

        if (name != NULL && g_strcmp0 (name, post->author) != 0)
        {
            g_free (post->author);
            post->author = g_strdup (name);
        }
    }
    if (session->found->len != 0)
        session->notify (MM_FOUND, NULL, session->notify_data);
    if (session->ready)
        session->notify (MM_CHANNELS, NULL, session->notify_data);
}

/* --------------------------------------------------------------------------------------------- */

static void
mm_add_channels (mm_session_t *session, const char *team_id, const char *team, GPtrArray *channels)
{
    g_autoptr (GHashTable) ids = g_hash_table_new (g_str_hash, g_str_equal);

    while (channels->len != 0)
    {
        channel_t *channel = g_ptr_array_steal_index (channels, 0);

        if (mm_find_channel (session, channel->id) != NULL)
        {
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
static channel_t *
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

static void
mm_drop_channel (mm_session_t *session, channel_t *channel)
{
    gboolean found = FALSE;
    guint index;

    if (!g_ptr_array_find (session->channels, channel, &index))
        return;

    g_ptr_array_add (session->left, g_ptr_array_steal_index (session->channels, index));
    channel->gone = TRUE;
    session->version++;
    if (session->selected == channel)
        session->selected = NULL;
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
static void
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
static void
mm_relist (mm_session_t *session, const char *team_id, const GPtrArray *channels)
{
    g_autoptr (GHashTable) ids = g_hash_table_new (g_str_hash, g_str_equal);

    for (guint i = 0; i < channels->len; i++)
    {
        const channel_t *channel = g_ptr_array_index ((GPtrArray *) channels, i);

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

static void
mm_choice_free (gpointer data)
{
    mm_choice_t *choice = data;

    g_free (choice->id);
    g_free (choice->label);
    g_free (choice);
}

/* --------------------------------------------------------------------------------------------- */

static char *
mm_person_label (JsonObject *object)
{
    static const char *const members[] = { "first_name", "last_name", "nickname" };
    GString *label = g_string_new (mm_json_string (object, "username"));
    g_autofree char *line = NULL;

    for (guint i = 0; i < G_N_ELEMENTS (members); i++)
    {
        const char *name = mm_json_string (object, members[i]);

        if (name != NULL && *name != '\0')
            g_string_append_printf (label, i == 0 ? "  %s" : i == 1 ? " %s" : " (%s)", name);
    }
    line = g_string_free (label, FALSE);
    return model_label (line);
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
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
            g_hash_table_replace (session->users, g_strdup (id), model_label (handle));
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

/* What a post says in a notification. Direct messages have the name in the title. */
static char *
mm_post_notice (const mm_session_t *session, const channel_t *channel, const post_t *post)
{
    const char *author = channel->type == 'D' ? NULL
        : g_hash_table_lookup (session->users, post->user_id);
    const char *text = post->text;

    if (*text == '\0' && post->files != NULL && post->files->len != 0)
        text = ((const post_file_t *) g_ptr_array_index (post->files, 0))->name;
    return mm_notice_body (author, text);
}

/* --------------------------------------------------------------------------------------------- */

char *
mm_notice_body (const char *author, const char *text)
{
    g_auto (GStrv) lines = g_strsplit (text, "\n", -1);
    g_autofree char *whole = NULL;
    g_autofree char *start = NULL;
    g_autofree char *body = NULL;

    for (char **line = lines; *line != NULL; line++)
    {
        char *label = model_label (*line);

        g_free (*line);
        *line = label;
    }
    whole = g_strjoinv ("\n", lines);
    if (g_utf8_strlen (whole, -1) > NOTICE_CHARS)
    {
        g_autofree char *cut = g_utf8_substring (whole, 0, NOTICE_CHARS);

        start = g_strconcat (cut, "...", (char *) NULL);
    }
    body = g_strdup_printf ("%s%s%s", author != NULL ? author : "", author != NULL ? ": " : "",
                            start != NULL ? start : *whole != '\0' ? whole : "New message");
    // The desktop takes tags for formatting.
    return g_markup_escape_text (body, -1);
}

/* --------------------------------------------------------------------------------------------- */

static void
mm_desktop_notify (const mm_session_t *session, const channel_t *channel, char *body)
{
    char command[] = "notify-send";
    char with_sound[] = "--hint=string:sound-name:message-new-instant";
    char silent[] = "--hint=boolean:suppress-sound:true";
    char separator[] = "--";
    char message[] = "New message";
    char unknown[] = "Direct message";
    // The name of someone new is not here yet.
    char *title = channel->peer_id != NULL && !g_hash_table_contains (session->users, channel->peer_id)
        ? unknown : channel->name;
    char *argv[] = { command, with_sound, separator, title, body != NULL ? body : message,
                     NULL };

    if (!session->notifications)
        return;
    // Not every desktop plays the sound it is asked for.
    if (sound_play (channel->sound != NULL ? channel->sound : session->sound, NULL))
        argv[1] = silent;
    (void) g_spawn_async (NULL, argv, NULL,
                          G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL
                          | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, NULL, NULL);
}

/* --------------------------------------------------------------------------------------------- */

static void
mm_view (mm_session_t *session, channel_t *channel)
{
    mm_job_t *job = mm_queue (session, MM_VIEW, g_strdup ("/channels/members/me/view"),
                              mm_json_view_body (channel->id), FALSE);
    job->channel = channel;
}

/* --------------------------------------------------------------------------------------------- */

static void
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

static void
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

        if (job->operation == MM_POSTS)
            channel->since_ms = MAX (channel->since_ms, post->update_ms);

        for (i = 0; i < channel->posts->len; i++)
        {
            const post_t *existing = g_ptr_array_index (channel->posts, i);

            if (g_strcmp0 (existing->id, post->id) == 0)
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
        {
            g_free (post->author);
            post->author = g_strdup (author);
        }
        else
            g_hash_table_add (ids, post->user_id);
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

static post_t *
mm_find_post (channel_t *channel, const char *id, const char *pending_id)
{
    post_t *pending = NULL;
    guint i;

    for (i = 0; i < channel->posts->len; i++)
    {
        post_t *post = g_ptr_array_index (channel->posts, i);

        if (id != NULL && g_strcmp0 (post->id, id) == 0)
            return post;
        if (pending_id != NULL && *pending_id != '\0' && g_strcmp0 (post->pending_id, pending_id) == 0)
            pending = post;
    }
    return pending;
}

static void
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

/* The server time of a sent post can differ from the local time it was placed by. */
static void
mm_set_post_time (channel_t *channel, post_t *post, gint64 time_ms)
{
    guint index;

    post->time_ms = time_ms;
    if (g_ptr_array_find (channel->posts, post, &index))
        mm_insert_post (channel, g_ptr_array_steal_index (channel->posts, index));
}

static gboolean
mm_merge_post (mm_session_t *session, channel_t *channel, post_t *post, const char *edit_base)
{
    post_t *existing = mm_find_post (channel, post->id,
                                     g_strcmp0 (post->user_id, session->me) == 0
                                     ? post->pending_id : NULL);
    const char *author = g_hash_table_lookup (session->users, post->user_id);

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
            existing->edit_ms = post->edit_ms;
        }
        if (pending || post->update_ms >= existing->update_ms)
            existing->reply_count = post->reply_count;
        if (post->files != NULL)
        {
            g_clear_pointer (&existing->files, g_ptr_array_unref);
            existing->files = g_steal_pointer (&post->files);
        }
        existing->update_ms = pending ? post->update_ms : MAX (existing->update_ms, post->update_ms);
        if (post->deleted)
            channel_delete_post (channel, existing);
        existing->delivery = POST_DELIVERED;
        post_free (post);
        return FALSE;
    }

    if (author != NULL)
    {
        g_free (post->author);
        post->author = g_strdup (author);
    }
    else
    {
        g_autoptr (GHashTable) ids = g_hash_table_new (g_str_hash, g_str_equal);

        g_hash_table_add (ids, post->user_id);
        mm_queue_users (session, ids);
    }
    mm_insert_post (channel, post);
    return TRUE;
}

static JsonObject *
mm_ws_object (JsonParser *parser, const char *payload)
{
    JsonNode *root;

    if (payload == NULL || !json_parser_load_from_data (parser, payload, -1, NULL))
        return NULL;
    root = json_parser_get_root (parser);
    return root != NULL && JSON_NODE_HOLDS_OBJECT (root) ? json_node_get_object (root) : NULL;
}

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
    }
    mm_start_next (session);
}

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

static mm_job_t *
mm_active_view (mm_session_t *session, const channel_t *channel)
{
    mm_job_t *job = session->active;

    return job != NULL && job->operation == MM_VIEW && job->channel == channel ? job : NULL;
}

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
            return TRUE;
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
            if (view != NULL)
            {
                view->unread = 0;
                view->mentions = 0;
            }
            session->notify (MM_CHANNELS, NULL, session->notify_data);
        }
        return;
    }
    if (mm_ws_membership (session, event, root, data))
        return;
    if (strcmp (event, "posted") != 0 && strcmp (event, "post_edited") != 0
        && strcmp (event, "post_deleted") != 0)
        return;

    post_parser = json_parser_new ();
    object = mm_ws_object (post_parser, mm_json_string (data, "post"));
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
            g_autofree char *first = mm_notice_body (author, post->text);

            mm_fetch_channel (session, id, FALSE, g_strcmp0 (post->user_id, session->me) != 0, first);
            post_free (post);
        }
        mm_start_next (session);
    }
    if (channel == NULL || (post = mm_json_post (object)) == NULL)
        return;
    post->deleted |= strcmp (event, "post_deleted") == 0;
    if (post->edit_ms == 0 && strcmp (event, "post_edited") == 0)
        post->edit_ms = post->update_ms;
    if (channel->sync_epoch == session->ws_epoch)
        channel->since_ms = MAX (channel->since_ms, post->update_ms);
    const gboolean incoming = g_strcmp0 (post->user_id, session->me) != 0;
    g_autofree char *text = g_strdup (post->text);
    g_autofree char *notice = mm_post_notice (session, channel, post);
    const gboolean added = mm_merge_post (session, channel, post, NULL) && strcmp (event, "posted") == 0;

    // Notes to oneself from another device. Those from here are in the list already.
    if (added && !incoming && session->selected != channel && channel->notify == NOTIFY_ALL
        && g_strcmp0 (channel->peer_id, session->me) == 0)
        mm_desktop_notify (session, channel, notice);
    if (added && incoming)
    {
        channel->total_posts++;
        if (session->selected == channel)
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
            if (mm_session_notifies (session, channel, text, mentioned))
                mm_desktop_notify (session, channel, notice);
            session->notify (MM_CHANNELS, NULL, session->notify_data);
        }
    }
    session->notify (MM_POST, channel, session->notify_data);
    mm_start_next (session);
}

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
        session->ws_online = FALSE;
        session->ws_status = "Connecting WebSocket...";
        break;
    case WS_RETRYING:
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

static void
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

static void
mm_found_free (gpointer data)
{
    mm_found_t *found = data;

    post_free (found->post);
    g_free (found);
}

static void
mm_add_found (mm_session_t *session, GPtrArray *posts)
{
    g_autoptr (GHashTable) ids = g_hash_table_new (g_str_hash, g_str_equal);

    while (posts->len != 0)
    {
        post_t *post = g_ptr_array_steal_index (posts, 0);
        channel_t *channel = post->channel_id != NULL ? mm_find_channel (session, post->channel_id) : NULL;
        const char *author = g_hash_table_lookup (session->users, post->user_id);
        // Direct messages come with every team.
        gboolean known = channel == NULL || post->deleted;
        mm_found_t *found;
        guint place = session->found->len;

        for (guint i = 0; i < session->found->len && !known; i++)
        {
            const post_t *other = ((const mm_found_t *) g_ptr_array_index (session->found, i))->post;

            known = strcmp (other->id, post->id) == 0;
            if (other->time_ms < post->time_ms)
                place = MIN (place, i);
        }
        if (known)
        {
            post_free (post);
            continue;
        }
        if (author != NULL)
        {
            g_free (post->author);
            post->author = g_strdup (author);
        }
        else
            g_hash_table_add (ids, post->user_id);
        found = g_new (mm_found_t, 1);
        found->channel = channel;
        found->post = post;
        g_ptr_array_insert (session->found, (gint) place, found);
    }
    mm_queue_users (session, ids);
}

static gboolean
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
                g_hash_table_replace (session->users, g_strdup (id), model_label (name));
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
    case MM_SEARCH:
    {
        g_autoptr (GPtrArray) posts = mm_json_posts (root, NULL);

        if (posts == NULL)
            return FALSE;
        if (job->search == session->search)
        {
            session->search_left--;
            mm_add_found (session, posts);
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
        }
        if (job->operation != MM_CHANNEL || job->open)
            session->notify (MM_OPENED, channel, session->notify_data);
        else
            session->notify (MM_CHANNELS, NULL, session->notify_data);
        if (job->announce && !known
            && mm_session_notifies (session, channel, NULL, channel->mentions > 0))
            mm_desktop_notify (session, channel, job->notice);
        return TRUE;
    }
    case MM_FIND_CHANNELS:
    case MM_FIND_PEOPLE:
        return mm_add_choices (session, job, array);
    case MM_LEAVE:
        mm_drop_channel (session, job->channel);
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
            mm_job_failed (session, job);
        if (session->stopped)
        {
            ws_worker_stop (session->ws);
            mm_clear_queue (session);
        }

        // Never expose an error string supplied by the server or curl on the screen.
        mm_status (session, status == 401 ? "Session expired. Use File > Sign in."
                    : status == 429 ? "Rate limited. Wait before trying again."
                    : status == 403 && session->stopped ? "Access denied. Check permissions and restart."
                    : job != NULL && job->operation == MM_SEND ? "Message delivery failed."
                    : job != NULL && job->operation == MM_EDIT ? "Message update failed."
                    : job != NULL && job->operation == MM_DELETE ? "Message deletion failed."
                    : job != NULL && job->operation == MM_SEARCH ? "Search failed."
                    : job != NULL && mm_job_is_of_channel (job) ? "Channel request failed."
                    : "Mattermost request failed.");
    }
    else if (g_queue_is_empty (&session->queue) && !session->ready && !session->stopped)
    {
        session->ready = TRUE;
        mm_start_ws (session);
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

static gboolean
mm_available (mm_session_t *session)
{
    return !session->stopped && g_get_monotonic_time () >= session->retry_at;
}

/* --------------------------------------------------------------------------------------------- */

static void
mm_start_next (mm_session_t *session)
{
    if (session->active != NULL || !mm_available (session))
        return;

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
        if ((job->operation == MM_VIEW || job->operation == MM_POSTS || job->operation == MM_BEFORE)
            && session->selected != job->channel)
        {
            if (job->operation != MM_VIEW)
                job->channel->loading = FALSE;
            mm_job_free (job);
            continue;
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

static void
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
    session->notifications = TRUE;
    session->sound = g_strdup ("");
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
    g_free (session->sound);
    g_ptr_array_unref (session->channels);
    g_ptr_array_unref (session->trace);
    g_ptr_array_unref (session->found);
    g_ptr_array_unref (session->choices);
    g_ptr_array_unref (session->left);
    g_hash_table_unref (session->teams);
    g_hash_table_unref (session->users);
    g_free (session->token_file);
    g_free (session->host);
    g_free (session->me);
    g_free (session);
}

/* --------------------------------------------------------------------------------------------- */

const GPtrArray *
mm_session_channels (const mm_session_t *session)
{
    return session->channels;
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

/* The server finds whole words: ask it for the words that begin so. */
static char *
mm_search_terms (const char *terms)
{
    g_auto (GStrv) words = NULL;
    GString *result;

    // A phrase is meant as it is.
    if (strchr (terms, '"') != NULL)
        return g_strdup (terms);

    words = g_strsplit_set (terms, " \t", -1);
    result = g_string_new (NULL);
    for (char **word = words; *word != NULL; word++)
    {
        const char *p = *word;

        if (*p == '\0')
            continue;
        while (*p != '\0' && g_unichar_isalnum (g_utf8_get_char (p)))
            p = g_utf8_next_char (p);
        // "from:" and the like take whole names.
        g_string_append_printf (result, "%s%s%s", result->len != 0 ? " " : "", *word,
                                *p == '\0' && g_utf8_strlen (*word, -1) >= 3 ? "*" : "");
    }
    return g_string_free (result, FALSE);
}

/* --------------------------------------------------------------------------------------------- */

/* The posts that are loaded can be searched better than the server does. */
static void
mm_search_loaded (mm_session_t *session, const char *terms)
{
    g_autoptr (fuzzy_t) fuzzy = fuzzy_new (terms);
    g_autoptr (GPtrArray) posts = g_ptr_array_new_with_free_func (post_free);

    for (guint i = 0; i < session->channels->len; i++)
    {
        const channel_t *channel = g_ptr_array_index (session->channels, i);

        for (guint j = 0; j < channel->posts->len; j++)
        {
            const post_t *post = g_ptr_array_index (channel->posts, j);
            post_t *copy;

            if (post->id == NULL || post->deleted || fuzzy_match (fuzzy, post->text) == FUZZY_NONE)
                continue;
            copy = post_new (post->time_ms, post->author, post->text);
            copy->id = g_strdup (post->id);
            copy->user_id = g_strdup (post->user_id);
            copy->root_id = g_strdup (post->root_id);
            copy->channel_id = g_strdup (channel->id);
            g_ptr_array_add (posts, copy);
        }
    }
    mm_add_found (session, posts);
}

/* --------------------------------------------------------------------------------------------- */

void
mm_session_search (mm_session_t *session, const char *terms)
{
    g_autofree char *query = NULL;
    GHashTableIter iter;
    gpointer team;

    session->search++;
    session->search_left = 0;
    g_ptr_array_set_size (session->found, 0);
    if (*terms == '\0' || !session->ready || !mm_available (session))
        return;

    mm_search_loaded (session, terms);
    query = mm_search_terms (terms);
    g_hash_table_iter_init (&iter, session->teams);
    while (g_hash_table_iter_next (&iter, &team, NULL))
    {
        g_autofree char *id = mm_url_part (team);
        mm_job_t *job = mm_queue (session, MM_SEARCH, g_strdup_printf ("/teams/%s/posts/search", id),
                                  mm_json_search_body (query), TRUE);

        job->search = session->search;
        session->search_left++;
    }
    mm_start_next (session);
}

/* --------------------------------------------------------------------------------------------- */

const GPtrArray *
mm_session_found (const mm_session_t *session, gboolean *busy)
{
    *busy = session->search_left != 0;
    return session->found;
}

/* --------------------------------------------------------------------------------------------- */

void
mm_session_set_notifications (mm_session_t *session, gboolean enable)
{
    session->notifications = enable;
}

/* --------------------------------------------------------------------------------------------- */

void
mm_session_set_sound (mm_session_t *session, const char *sound)
{
    g_free (session->sound);
    session->sound = g_strdup (sound);
}

/* --------------------------------------------------------------------------------------------- */

void
mm_session_set_notify_rule (mm_session_t *session, notify_t rule)
{
    session->notify_rule = rule;
}

/* --------------------------------------------------------------------------------------------- */

/* To the server every direct message is a mention. Look for the name in it. */
static gboolean
mm_names_user (const mm_session_t *session, const char *text)
{
    const char *me = session->me != NULL ? g_hash_table_lookup (session->users, session->me) : NULL;
    const char *names[] = { me, "all", "channel", "here" };

    for (const char *p = text; p != NULL && (p = strchr (p, '@')) != NULL; p++)
        for (guint i = 0; i < G_N_ELEMENTS (names); i++)
        {
            const gsize len = names[i] != NULL ? strlen (names[i]) : 0;
            const char *end;

            if (len == 0 || g_ascii_strncasecmp (p + 1, names[i], len) != 0)
                continue;
            // A dot may end the sentence.
            for (end = p + 1 + len; *end == '.'; end++)
                ;
            if (!g_ascii_isalnum (*end) && *end != '_' && *end != '-')
                return TRUE;
        }
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
mm_session_notifies (const mm_session_t *session, const channel_t *channel, const char *text,
                     gboolean mentioned)
{
    const gboolean direct = channel->type == 'D' || channel->type == 'G';

    switch (channel->notify != NOTIFY_DEFAULT ? channel->notify : session->notify_rule)
    {
    case NOTIFY_ALL:
        return TRUE;
    case NOTIFY_MENTIONS:
        return direct ? mm_names_user (session, text) : mentioned;
    case NOTIFY_NONE:
        return FALSE;
    default:
        return direct || mentioned;
    }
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

/* --------------------------------------------------------------------------------------------- */

void
mm_session_select (mm_session_t *session, channel_t *channel)
{
    session->selected = channel;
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

    pending_id = g_uuid_string_random ();
    author = g_hash_table_lookup (session->users, session->me);
    post = post_new (g_get_real_time () / 1000, author, message);
    post->user_id = g_strdup (session->me);
    post->pending_id = g_strdup (pending_id);
    post->root_id = g_strdup (root_id);
    post->delivery = POST_PENDING;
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

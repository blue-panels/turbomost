/* turbomost: the Mattermost session: the slash commands. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/mm/private.h"

#define GOTO_SECONDS 10

/* --------------------------------------------------------------------------------------------- */
/* The team the commands of a channel are of; any one for a conversation with people */
static const char *
mm_command_team (const mm_session_t *session, const channel_t *channel)
{
    GHashTableIter iter;
    gpointer team;

    if (channel->team_id != NULL && *channel->team_id != '\0')
        return channel->team_id;
    if (session->last_team != NULL && g_hash_table_contains (session->teams, session->last_team))
        return session->last_team;
    g_hash_table_iter_init (&iter, session->teams);
    return g_hash_table_iter_next (&iter, &team, NULL) ? team : NULL;
}

/* --------------------------------------------------------------------------------------------- */
const GPtrArray *
mm_session_commands (mm_session_t *session, const channel_t *channel)
{
    const char *team = mm_command_team (session, channel);
    gpointer commands = NULL;

    if (team == NULL || !session->ready || !mm_available (session))
        return NULL;
    // Asked for once: NULL stands for an answer on its way.
    if (!g_hash_table_lookup_extended (session->commands, team, NULL, &commands)
        && g_get_monotonic_time () >= session->commands_at)
    {
        g_autofree char *part = mm_url_part (team);
        mm_job_t *job = mm_queue (session, MM_COMMANDS,
                                  g_strdup_printf ("/teams/%s/commands/autocomplete", part), NULL, FALSE);

        job->team_id = g_strdup (team);
        g_hash_table_insert (session->commands, g_strdup (team), NULL);
        mm_start_next (session);
    }
    return commands;
}

/* --------------------------------------------------------------------------------------------- */
/* Not asked for with each key: what the server denies is none until the connection comes again, and
   the rest waits for a while. */
void
mm_commands_failed (mm_session_t *session, const mm_job_t *job)
{
    if (job->denied)
        g_hash_table_replace (session->commands, g_strdup (job->team_id),
                              g_ptr_array_new_with_free_func (command_free));
    else
    {
        g_hash_table_remove (session->commands, job->team_id);
        session->commands_at = g_get_monotonic_time () + 10 * G_USEC_PER_SEC;
    }
}

/* --------------------------------------------------------------------------------------------- */
static gint
mm_command_order (gconstpointer a, gconstpointer b)
{
    return strcmp ((*(const command_t *const *) a)->trigger, (*(const command_t *const *) b)->trigger);
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_commands_list (mm_session_t *session, const mm_job_t *job, JsonArray *array)
{
    // These are done by the client of Mattermost and mean nothing here.
    static const char *const other[] = { "collapse", "expand", "logout", "marketplace", "search",
                                         "settings", "shortcuts", NULL };
    GPtrArray *commands = g_ptr_array_new_with_free_func (command_free);

    for (guint i = 0; i < json_array_get_length (array); i++)
    {
        JsonNode *node = json_array_get_element (array, i);
        JsonObject *object = JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
        const char *trigger = object != NULL ? mm_json_string (object, "trigger") : NULL;
        const char *about = object != NULL ? mm_json_string (object, "auto_complete_desc") : NULL;
        const char *hint = object != NULL ? mm_json_string (object, "auto_complete_hint") : NULL;
        g_autofree char *name = trigger != NULL ? model_label (trigger) : NULL;
        command_t *command;

        // A name with a space in it would be another command with an argument.
        if (name == NULL || *name == '\0' || strpbrk (name, " /") != NULL || g_strv_contains (other, name))
            continue;
        command = g_new0 (command_t, 1);
        command->trigger = g_steal_pointer (&name);
        command->about = model_label (about != NULL ? about : "");
        command->hint = model_label (hint != NULL ? hint : "");
        g_ptr_array_add (commands, command);
    }
    g_ptr_array_sort (commands, mm_command_order);
    g_hash_table_replace (session->commands, g_strdup (job->team_id), commands);
    session->notify (MM_COMMANDS_CAME, NULL, session->notify_data);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
gboolean
mm_session_command (mm_session_t *session, channel_t *channel, const char *text, const char *root_id)
{
    const char *team;
    mm_job_t *job;

    if (channel == NULL || channel->id == NULL || !session->ready || !mm_available (session))
        return FALSE;
    team = mm_command_team (session, channel);
    if (team == NULL)
        return FALSE;
    job = mm_queue (session, MM_COMMAND, g_strdup ("/commands/execute"),
                    mm_json_command_body (channel->id, team, root_id, text), FALSE);
    job->channel = channel;
    job->team_id = g_strdup (team);
    job->post_id = g_strdup (root_id);
    job->notice = g_strdup (text);
    job->asked_at = g_get_monotonic_time ();
    mm_start_next (session);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
void
mm_command_failed (mm_session_t *session, const mm_job_t *job, gboolean unknown)
{
    session->refused = (mm_refused_t) { job->notice, job->post_id, unknown, NULL };
    session->notify (MM_COMMAND_FAILED, job->channel, session->notify_data);
    session->refused = (mm_refused_t) { 0 };
}

/* --------------------------------------------------------------------------------------------- */
const mm_refused_t *
mm_session_refused (const mm_session_t *session)
{
    return &session->refused;
}

/* --------------------------------------------------------------------------------------------- */
const char *
mm_session_goto (const mm_session_t *session)
{
    return session->go_to;
}

/* --------------------------------------------------------------------------------------------- */
/* Where a command leads: /team/channels/NAME and /team/messages/@USER are opened here, the rest is
   for the user of the session. */
static void
mm_command_goto (mm_session_t *session, const mm_job_t *job, const char *location)
{
    g_auto (GStrv) parts = g_strsplit (location, "/", -1);
    const guint count = g_strv_length (parts);
    g_autofree char *name = NULL;
    g_autofree char *part = NULL;
    const char *team_id = NULL;
    mm_job_t *next;

    if (*location == '/' && count == 4 && *parts[3] != '\0'
        && (strcmp (parts[2], "channels") == 0 || strcmp (parts[2], "messages") == 0))
    {
        team_id = g_hash_table_lookup (session->team_names, parts[1]);
        // One in a team the user is not in is for the browser.
        if (team_id != NULL || strcmp (parts[2], "messages") == 0 || g_hash_table_size (session->team_names) == 0)
            name = g_uri_unescape_string (parts[3], NULL);
    }
    if (name == NULL || name[0] == '\0' || (name[0] == '@' && name[1] == '\0'))
    {
        session->go_to = location;
        session->notify (MM_GOTO, NULL, session->notify_data);
        session->go_to = NULL;
        return;
    }
    part = mm_url_part (name[0] == '@' ? name + 1 : name);
    if (name[0] == '@')
        next = mm_queue (session, MM_PERSON, g_strdup_printf ("/users/username/%s", part), NULL, FALSE);
    else
    {
        g_autofree char *team = mm_url_part (team_id != NULL ? team_id : job->team_id);

        next = mm_queue (session, MM_CHANNEL_NAME,
                         g_strdup_printf ("/teams/%s/channels/name/%s", team, part), NULL, FALSE);
    }
    next->asked_at = job->asked_at;
}

/* --------------------------------------------------------------------------------------------- */
/* Whether a command was run too long ago to take the user elsewhere: there is something else now. */
gboolean
mm_job_is_late (const mm_job_t *job)
{
    return job->asked_at != 0 && g_get_monotonic_time () - job->asked_at > GOTO_SECONDS * G_USEC_PER_SEC;
}

/* --------------------------------------------------------------------------------------------- */
/* What it says comes as a message: of the channel, or for the user alone. */
gboolean
mm_command_done (mm_session_t *session, const mm_job_t *job, JsonObject *object)
{
    const char *location = mm_json_string (object, "goto_location");

    if (location != NULL && *location != '\0' && !mm_job_is_late (job))
        mm_command_goto (session, job, location);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */
static post_t *
mm_find_ephemeral (const mm_session_t *session, const char *id, channel_t **channel)
{
    for (guint i = 0; i < session->channels->len; i++)
    {
        channel_t *each = g_ptr_array_index (session->channels, i);

        for (guint j = 0; j < each->posts->len; j++)
        {
            post_t *post = g_ptr_array_index (each->posts, j);

            if (post->ephemeral && g_strcmp0 (post->id, id) == 0)
            {
                *channel = each;
                return post;
            }
        }
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */
/* A message for the user alone, which the server does not keep: it comes with an event of its own,
   and is changed and taken away with those of others. It has no part in the history, in what is
   read and in what is being sent. FALSE for another event */
gboolean
mm_ws_ephemeral (mm_session_t *session, const char *event, JsonObject *data)
{
    const gboolean own = strcmp (event, "ephemeral_message") == 0;
    const gboolean deleted = strcmp (event, "post_deleted") == 0;
    g_autoptr (JsonParser) parser = NULL;
    g_autoptr (GHashTable) ids = NULL;
    const char *text = mm_json_string (data, "post");
    JsonNode *root;
    JsonObject *object;
    channel_t *channel = NULL;
    post_t *post, *shown;

    if (!own && strcmp (event, "posted") != 0 && strcmp (event, "post_edited") != 0 && !deleted)
        return FALSE;
    // Most of the others are not: the text tells without being read whole.
    if (!own && !deleted && (text == NULL || strstr (text, "system_ephemeral") == NULL))
        return FALSE;
    parser = json_parser_new ();
    root = text != NULL && json_parser_load_from_data (parser, text, -1, NULL) ? json_parser_get_root (parser) : NULL;
    object = root != NULL && JSON_NODE_HOLDS_OBJECT (root) ? json_node_get_object (root) : NULL;
    if (object == NULL || (!own && !deleted && g_strcmp0 (mm_json_string (object, "type"), "system_ephemeral") != 0))
        return own;

    shown = mm_find_ephemeral (session, mm_json_string (object, "id"), &channel);
    if (deleted)
    {
        // Told of with the ID alone, it may be a message of a channel as well.
        if (shown == NULL)
            return FALSE;
        shown->deleted = TRUE;
        session->notify (MM_POST, channel, session->notify_data);
        return TRUE;
    }
    post = mm_json_post (object);
    if (post == NULL)
        return TRUE;
    if (shown != NULL)
    {
        g_free (shown->text);
        shown->text = g_steal_pointer (&post->text);
        g_clear_pointer (&shown->attachments, g_ptr_array_unref);
        shown->attachments = g_steal_pointer (&post->attachments);
        post_free (post);
    }
    else
    {
        channel = post->channel_id != NULL ? mm_find_channel (session, post->channel_id) : NULL;
        if (channel == NULL || post->deleted || mm_find_post (channel, post->id, NULL) != NULL)
        {
            post_free (post);
            return TRUE;
        }
        post->ephemeral = TRUE;
        ids = g_hash_table_new (g_str_hash, g_str_equal);
        if (g_hash_table_contains (session->users, post->user_id))
            (void) post_set_author (post, g_hash_table_lookup (session->users, post->user_id));
        else
            g_hash_table_add (ids, post->user_id);
        mm_insert_post (channel, post);
        mm_queue_users (session, ids);
    }
    session->notify (MM_POST, channel, session->notify_data);
    mm_start_next (session);
    return TRUE;
}

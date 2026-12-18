/* turbomost: turbomost ctl schedule, scheduled, reschedule and unschedule. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "private.h"

/* --------------------------------------------------------------------------------------------- */

/* A message put off on the server; @id of one there to be changed, NULL for a new one */
static char *
ctl_schedule_body (const char *id, const char *channel_id, const char *root_id, const char *text,
                   const GPtrArray *ids, gint64 at_ms)
{
    g_autoptr (JsonBuilder) builder = json_builder_new ();
    g_autoptr (JsonGenerator) generator = json_generator_new ();
    g_autoptr (JsonNode) root = NULL;

    json_builder_begin_object (builder);
    if (id != NULL)
    {
        json_builder_set_member_name (builder, "id");
        json_builder_add_string_value (builder, id);
    }
    json_builder_set_member_name (builder, "channel_id");
    json_builder_add_string_value (builder, channel_id);
    json_builder_set_member_name (builder, "root_id");
    json_builder_add_string_value (builder, root_id != NULL ? root_id : "");
    json_builder_set_member_name (builder, "message");
    json_builder_add_string_value (builder, text);
    json_builder_set_member_name (builder, "scheduled_at");
    json_builder_add_int_value (builder, at_ms);
    if (ids != NULL && ids->len != 0)
    {
        json_builder_set_member_name (builder, "file_ids");
        json_builder_begin_array (builder);
        for (guint i = 0; i < ids->len; i++)
            json_builder_add_string_value (builder, g_ptr_array_index ((GPtrArray *) ids, i));
        json_builder_end_array (builder);
    }
    json_builder_end_object (builder);
    root = json_builder_get_root (builder);
    json_generator_set_root (generator, root);
    return json_generator_to_data (generator, NULL);
}

/* --------------------------------------------------------------------------------------------- */

/* Whether the server keeps scheduled messages itself: 1 yes, 0 no, -1 not known, the reason told */
static int
ctl_server_schedules (const ctl_target_t *target)
{
    g_autoptr (JsonParser) config = ctl_call (target, "GET", "/config/client?format=old", NULL);

    if (ctl_object (config) == NULL)
        return -1;
    return g_strcmp0 (mm_json_string (ctl_object (config), "ScheduledPosts"), "true") == 0 ? 1 : 0;
}

/* --------------------------------------------------------------------------------------------- */

int
ctl_schedule (const ctl_target_t *target, const char *when, char **paths, const char *given)
{
    g_autoptr (GDateTime) now = g_date_time_new_now_local ();
    const gint64 at = when != NULL ? ctl_parse_when (when, now) : -1;
    g_autofree char *text = NULL;
    g_autoptr (GPtrArray) files = NULL;
    g_autofree char *shown = NULL;
    int remote;

    if (when == NULL || at < 0)
        return ctl_fail ("--at %s is not a time: HH:MM, DD.MM HH:MM, YYYY-MM-DD HH:MM, +15m, +2h, +1d, "
                         "tomorrow HH:MM", when != NULL ? when : "");
    if (at <= g_date_time_to_unix (now) * 1000)
        return ctl_fail ("--at %s has passed", when);
    text = ctl_text (given);
    if (text == NULL)
        return 1;
    // A command of the server is not a message: it would be posted as text.
    if (*text == '/')
        return ctl_fail ("a command cannot be scheduled; put a space before a text that begins with /");
    files = ctl_read_files (paths);
    if (files == NULL)
        return 1;
    if (*text == '\0' && files->len == 0)
        return ctl_fail ("there is nothing to send: give --text, --file or write the text to stdin");
    shown = ctl_time (at);
    // The text may have taken long to come: the time is looked at again.
    if (at <= g_get_real_time () / 1000)
        return ctl_fail ("--at %s has passed meanwhile", when);
    // Not known: not kept here in place of the server, which may send it itself.
    remote = ctl_server_schedules (target);
    if (remote < 0)
        return 1;
    if (remote == 1)
    {
        g_autoptr (GPtrArray) ids = ctl_upload (target, files);
        g_autofree char *body = NULL;
        g_autoptr (JsonParser) done = NULL;

        if (ids == NULL)
            return 1;
        body = ctl_schedule_body (NULL, target->channel_id, target->root_id, text, ids, at);
        done = ctl_call (target, "POST", "/posts/schedule", body);
        if (ctl_object (done) == NULL)
            return 1;
        printf ("Scheduled for %s; the server sends it.\n", shown);
        return 0;
    }
    {
        g_autofree char *id =
            scheduled_queue_add (target->host, target->channel_id, target->root_id, text, files, at);

        if (id == NULL)
            return ctl_fail ("the queue of the scheduled messages could not be written");
        if (scheduled_queue_wake ())
            printf ("Scheduled for %s; turbomost sends it, with a timer while it is closed.\n", shown);
        else
            printf ("Scheduled for %s; turbomost sends it only while it runs.\n", shown);
    }
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

/* One scheduled message: a line and the start of its text, or with @json an object with all of it */
static void
ctl_print_scheduled (const ctl_target_t *target, GHashTable *names, JsonBuilder *json, const char *id, gint64 at_ms,
                     const char *channel_id, const char *root_id, const char *message, const char *error,
                     const char *who)
{
    g_autofree char *when = ctl_time (at_ms);

    if (json != NULL)
    {
        g_autofree char *base = ctl_link_base (target->host);

        json_builder_begin_object (json);
        json_builder_set_member_name (json, "id");
        json_builder_add_string_value (json, id);
        json_builder_set_member_name (json, "server");
        json_builder_add_string_value (json, base);
        json_builder_set_member_name (json, "sender");
        json_builder_add_string_value (json, who);
        json_builder_set_member_name (json, "at");
        json_builder_add_int_value (json, at_ms);
        json_builder_set_member_name (json, "time");
        json_builder_add_string_value (json, when);
        json_builder_set_member_name (json, "channel_id");
        json_builder_add_string_value (json, channel_id);
        json_builder_set_member_name (json, "channel");
        json_builder_add_string_value (json, ctl_channel_name (target, names, channel_id));
        if (root_id != NULL && *root_id != '\0')
        {
            g_autofree char *link = g_strdup_printf ("%s/_redirect/pl/%s", base, root_id);

            json_builder_set_member_name (json, "root_id");
            json_builder_add_string_value (json, root_id);
            json_builder_set_member_name (json, "thread");
            json_builder_add_string_value (json, link);
        }
        if (error != NULL)
        {
            json_builder_set_member_name (json, "error");
            json_builder_add_string_value (json, error);
        }
        json_builder_set_member_name (json, "text");
        json_builder_add_string_value (json, message);
        json_builder_end_object (json);
        return;
    }
    {
        g_autofree char *line = g_utf8_validate (message, -1, NULL)
            ? g_utf8_substring (message, 0, MIN (80, g_utf8_strlen (message, -1))) : g_strdup ("?");

        g_strdelimit (line, "\n\t", ' ');
        ctl_print ("%s  %s  (%s, id %s)%s%s\n  %s\n", when, ctl_channel_name (target, names, channel_id), who,
                   id != NULL ? id : "?", error != NULL ? "  ! " : "", error != NULL ? error : "", line);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* The messages a server keeps to send later, of all teams of the user: JsonObject; @failed counts a
   list not had */
static GPtrArray *
ctl_server_scheduled (const ctl_target_t *target, int *failed)
{
    GPtrArray *found = g_ptr_array_new_with_free_func ((GDestroyNotify) json_object_unref);
    g_autoptr (JsonParser) teams = ctl_call (target, "GET", "/users/me/teams", NULL);
    JsonArray *array = ctl_array (teams);

    *failed += array == NULL;
    for (guint i = 0; array != NULL && i < json_array_get_length (array); i++)
    {
        const char *team = mm_json_string (json_array_get_object_element (array, i), "id");
        g_autofree char *part = team != NULL ? g_uri_escape_string (team, NULL, FALSE) : NULL;
        // The direct messages, which have no team, with the first one
        g_autofree char *path = g_strdup_printf ("/posts/scheduled/team/%s%s", part != NULL ? part : "",
                                                 i == 0 ? "?includeDirectChannels=true" : "");
        g_autoptr (JsonParser) list = team != NULL ? ctl_call (target, "GET", path, NULL) : NULL;
        JsonObject *object = ctl_object (list);
        g_autoptr (GList) members = object != NULL ? json_object_get_members (object) : NULL;

        *failed += object == NULL;
        for (GList *l = members; l != NULL; l = l->next)
        {
            JsonArray *posts = mm_json_array (object, l->data);

            for (guint j = 0; posts != NULL && j < json_array_get_length (posts); j++)
            {
                JsonObject *s = json_array_get_object_element (posts, j);

                if (s != NULL && mm_json_string (s, "channel_id") != NULL && mm_json_string (s, "id") != NULL)
                    g_ptr_array_add (found, json_object_ref (s));
            }
        }
    }
    return found;
}

/* --------------------------------------------------------------------------------------------- */

int
ctl_scheduled (const char *server, gboolean json)
{
    g_autoptr (JsonBuilder) builder = json ? json_builder_new () : NULL;
    g_autoptr (GPtrArray) servers = servers_load ();
    g_autoptr (GPtrArray) local = scheduled_queue_read ();
    gboolean matched = FALSE;
    int failed = 0;

    // Some missing is a failure: an empty list is not to be taken for it.
    if (local == NULL)
        failed += ctl_fail ("the queue of the scheduled messages could not be read");
    if (builder != NULL)
        json_builder_begin_array (builder);

    for (guint k = 0; k < servers->len; k++)
    {
        ctl_target_t target = { 0 };
        g_autoptr (GHashTable) names = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);

        if (server != NULL && !servers_same (g_ptr_array_index (servers, k), server))
            continue;
        matched = TRUE;
        target.host = g_strdup (g_ptr_array_index (servers, k));
        target.token = servers_token_file (target.host);
        if (builder == NULL)
        {
            g_autofree char *base = ctl_link_base (target.host);

            printf ("# %s\n", base);
        }
        for (guint i = 0; local != NULL && i < local->len; i++)
        {
            const scheduled_t *s = g_ptr_array_index (local, i);

            if (servers_same (s->host, target.host))
                ctl_print_scheduled (&target, names, builder, s->id, s->at_ms, s->channel_id, s->root_id, s->message,
                                     s->error, "turbomost");
        }
        switch (ctl_server_schedules (&target))
        {
        case -1:
            failed++;
            break;
        case 1:
        {
            g_autoptr (GPtrArray) posts = ctl_server_scheduled (&target, &failed);

            for (guint i = 0; i < posts->len; i++)
            {
                JsonObject *each = g_ptr_array_index (posts, i);
                const char *error = mm_json_string (each, "error_code");

                ctl_print_scheduled (&target, names, builder, mm_json_string (each, "id"),
                                     mm_json_integer (each, "scheduled_at"), mm_json_string (each, "channel_id"),
                                     mm_json_string (each, "root_id"),
                                     mm_json_string (each, "message") != NULL ? mm_json_string (each, "message") : "",
                                     error != NULL && *error != '\0' ? error : NULL, "server");
            }
            break;
        }
        default:
            break;
        }
        ctl_target_free (&target);
    }
    if (server != NULL && !matched)
        return ctl_fail ("turbomost is not signed in to %s", server);
    if (builder != NULL)
    {
        g_autoptr (JsonGenerator) generator = json_generator_new ();
        g_autoptr (JsonNode) root = NULL;
        g_autofree char *out = NULL;

        json_builder_end_array (builder);
        root = json_builder_get_root (builder);
        json_generator_set_root (generator, root);
        json_generator_set_pretty (generator, TRUE);
        out = json_generator_to_data (generator, NULL);
        printf ("%s\n", out);
    }
    return failed != 0 ? 1 : 0;
}

/* --------------------------------------------------------------------------------------------- */

/* One put off, by the ID scheduled shows, kept here or on a server: another time with @when, another
   text with @given, or taken away with @remove */
int
ctl_change_scheduled (const char *id, const char *server, const char *when, const char *given, gboolean remove)
{
    g_autoptr (GDateTime) now = g_date_time_new_now_local ();
    const gint64 at = when != NULL ? ctl_parse_when (when, now) : -1;
    g_autoptr (GPtrArray) local = scheduled_queue_read ();
    g_autoptr (GPtrArray) servers = servers_load ();
    int failed = local == NULL;

    if (when != NULL && at < 0)
        return ctl_fail ("--at %s is not a time: HH:MM, DD.MM HH:MM, YYYY-MM-DD HH:MM, +15m, +2h, +1d, "
                         "tomorrow HH:MM", when);
    if (when != NULL && at <= g_date_time_to_unix (now) * 1000)
        return ctl_fail ("--at %s has passed", when);
    if (given != NULL && *given == '\0')
        return ctl_fail ("--text is empty; to take the message away, use unschedule");
    if (given != NULL && *given == '/')
        return ctl_fail ("a command cannot be scheduled; put a space before a text that begins with /");

    // Kept here: changed in the queue, under its lock, in what is given only
    for (guint i = 0; local != NULL && i < local->len; i++)
    {
        const scheduled_t *s = g_ptr_array_index (local, i);
        g_autoptr (GPtrArray) after = NULL;
        const scheduled_t *now_kept = NULL;
        g_autofree char *shown = NULL;

        if (strcmp (s->id, id) != 0 || (server != NULL && !servers_same (s->host, server)))
            continue;
        if (remove ? !scheduled_queue_remove (id) : !scheduled_queue_change (id, given, at))
            return ctl_fail ("%s is being sent now, or the queue could not be written", id);
        if (remove)
        {
            // The timer for the next one, or none for none
            (void) scheduled_queue_wake ();
            printf ("Taken away; it is not sent.\n");
            return 0;
        }
        // As it is now: a time another gave meanwhile, or an error the text alone does not take away
        after = scheduled_queue_read ();
        for (guint j = 0; after != NULL && j < after->len && now_kept == NULL; j++)
            if (strcmp (((const scheduled_t *) g_ptr_array_index (after, j))->id, id) == 0)
                now_kept = g_ptr_array_index (after, j);
        if (now_kept != NULL && now_kept->error != NULL)
        {
            printf ("Changed; it is held: %s. Give it another time with --at to send it.\n", now_kept->error);
            return 0;
        }
        // An earlier time needs the timer set again.
        shown = ctl_time (now_kept != NULL ? now_kept->at_ms : at >= 0 ? at : s->at_ms);
        printf (scheduled_queue_wake () ? "Changed; turbomost sends it at %s, with a timer while it is closed.\n"
                                        : "Changed; turbomost sends it at %s, only while it runs.\n",
                shown);
        return 0;
    }

    // Kept by a server
    for (guint k = 0; k < servers->len; k++)
    {
        ctl_target_t target = { 0 };
        g_autoptr (GPtrArray) posts = NULL;
        JsonObject *found = NULL;
        int code = -1;

        if (server != NULL && !servers_same (g_ptr_array_index (servers, k), server))
            continue;
        target.host = g_strdup (g_ptr_array_index (servers, k));
        target.token = servers_token_file (target.host);
        switch (ctl_server_schedules (&target))
        {
        case 1:
            posts = ctl_server_scheduled (&target, &failed);
            for (guint i = 0; i < posts->len && found == NULL; i++)
                if (g_strcmp0 (mm_json_string (g_ptr_array_index (posts, i), "id"), id) == 0)
                    found = g_ptr_array_index (posts, i);
            break;
        case -1:
            failed++;
            break;
        default:
            break;
        }
        if (found != NULL)
        {
            g_autofree char *part = g_uri_escape_string (id, NULL, FALSE);
            g_autofree char *path = g_strdup_printf ("/posts/schedule/%s", part);
            g_autoptr (JsonParser) done = NULL;

            if (remove)
                done = ctl_call (&target, "DELETE", path, NULL);
            else
            {
                JsonArray *array = mm_json_array (found, "file_ids");
                g_autoptr (GPtrArray) files = g_ptr_array_new ();
                const char *message = mm_json_string (found, "message");
                const gint64 then = at >= 0 ? at : mm_json_integer (found, "scheduled_at");
                g_autofree char *body = NULL;

                for (guint i = 0; array != NULL && i < json_array_get_length (array); i++)
                    if (json_array_get_string_element (array, i) != NULL)
                        g_ptr_array_add (files, (gpointer) json_array_get_string_element (array, i));
                body = ctl_schedule_body (id, mm_json_string (found, "channel_id"), mm_json_string (found, "root_id"),
                                          given != NULL ? given : message != NULL ? message : "", files, then);
                done = ctl_call (&target, "PUT", path, body);
                if (done != NULL)
                {
                    g_autofree char *shown = ctl_time (then);

                    printf ("Changed; the server sends it at %s.\n", shown);
                }
            }
            if (done != NULL && remove)
                printf ("Taken away; it is not sent.\n");
            code = done != NULL ? 0 : 1;
        }
        ctl_target_free (&target);
        if (code >= 0)
            return code;
    }
    if (server != NULL && !g_ptr_array_find_with_equal_func (servers, server, (GEqualFunc) servers_same, NULL))
        return ctl_fail ("turbomost is not signed in to %s", server);
    return ctl_fail ("there is no scheduled message %s%s", id,
                     failed != 0 ? " (some lists could not be read)" : "");
}

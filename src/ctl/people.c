/* turbomost: turbomost ctl who and status. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "private.h"

/* --------------------------------------------------------------------------------------------- */

/* The time zone a user's settings give, NULL for none */
static const char *
ctl_user_zone (JsonObject *user)
{
    JsonNode *node = json_object_get_member (user, "timezone");
    JsonObject *zone = node != NULL && JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
    const char *automatic = zone != NULL ? mm_json_string (zone, "automaticTimezone") : NULL;
    const char *manual = zone != NULL ? mm_json_string (zone, "manualTimezone") : NULL;
    const gboolean use_automatic = zone == NULL || g_strcmp0 (mm_json_string (zone, "useAutomaticTimezone"), "false") != 0;
    const char *chosen = use_automatic ? automatic : manual;

    return chosen != NULL && *chosen != '\0' ? chosen : NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* Who a person is: the name, position, status, custom status, time zone and the time there now */
int
ctl_who (const char *who, const char *server, gboolean json)
{
    ctl_target_t target = { 0 };
    const char *name = *who == '@' ? who + 1 : who;
    g_autofree char *part = g_uri_escape_string (name, NULL, FALSE);
    g_autofree char *path = g_strdup_printf ("/users/username/%s", part);
    g_autoptr (JsonParser) answer = NULL;
    g_autoptr (JsonParser) state = NULL;
    g_autoptr (JsonParser) custom = NULL;
    JsonObject *user, *status, *props;
    JsonNode *node;
    const char *id, *zone, *custom_text = NULL, *custom_emoji = NULL;
    g_autofree char *full = NULL;
    g_autofree char *local = NULL;
    g_autofree char *active = NULL;
    g_autofree char *dnd_until = NULL;
    int code = 0;

    target.host = ctl_server (server);
    if (target.host == NULL)
        return ctl_fail (server != NULL ? "turbomost is not signed in to %s" : "turbomost is signed in to no server%s",
                         server != NULL ? server : "");
    target.token = servers_token_file (target.host);
    answer = ctl_call (&target, "GET", path, NULL);
    user = ctl_object (answer);
    id = user != NULL ? mm_json_string (user, "id") : NULL;
    if (id == NULL)
    {
        ctl_target_free (&target);
        return 1;
    }
    {
        g_autofree char *id_part = g_uri_escape_string (id, NULL, FALSE);
        g_autofree char *status_path = g_strdup_printf ("/users/%s/status", id_part);

        state = ctl_call (&target, "GET", status_path, NULL);
    }
    status = ctl_object (state);
    code = status == NULL;
    full = g_strstrip (g_strdup_printf ("%s %s", mm_json_string (user, "first_name") != NULL ? mm_json_string (user, "first_name") : "",
                                        mm_json_string (user, "last_name") != NULL ? mm_json_string (user, "last_name") : ""));
    zone = ctl_user_zone (user);
    if (zone != NULL)
    {
#if GLIB_CHECK_VERSION(2, 68, 0)
        g_autoptr (GTimeZone) there = g_time_zone_new_identifier (zone);
#else
        g_autoptr (GTimeZone) there = g_time_zone_new (zone);
#endif
        g_autoptr (GDateTime) now = there != NULL ? g_date_time_new_now (there) : NULL;

        local = now != NULL ? g_date_time_format (now, "%H:%M, %a %d.%m") : NULL;
    }
    if (status != NULL && mm_json_integer (status, "last_activity_at") > 0)
        active = ctl_time (mm_json_integer (status, "last_activity_at"));
    if (status != NULL && mm_json_integer (status, "dnd_end_time") > 0)
        dnd_until = ctl_time (mm_json_integer (status, "dnd_end_time") * 1000);
    // The custom status is JSON in a string of the props
    node = json_object_get_member (user, "props");
    props = node != NULL && JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
    if (props != NULL && mm_json_string (props, "customStatus") != NULL)
    {
        custom = json_parser_new ();
        if (json_parser_load_from_data (custom, mm_json_string (props, "customStatus"), -1, NULL)
            && ctl_object (custom) != NULL)
        {
            // One whose time is over is not shown; one for no time has the year 1.
            const char *expires = mm_json_string (ctl_object (custom), "expires_at");
            g_autoptr (GDateTime) until = expires != NULL ? g_date_time_new_from_iso8601 (expires, NULL) : NULL;
            g_autoptr (GDateTime) now = g_date_time_new_now_utc ();

            if (until == NULL || g_date_time_get_year (until) <= 1 || g_date_time_compare (until, now) > 0)
            {
                custom_text = mm_json_string (ctl_object (custom), "text");
                custom_emoji = mm_json_string (ctl_object (custom), "emoji");
            }
        }
    }
    if (json)
    {
        g_autoptr (JsonBuilder) builder = json_builder_new ();
        g_autoptr (JsonGenerator) generator = json_generator_new ();
        g_autoptr (JsonNode) root = NULL;
        g_autofree char *out = NULL;
        g_autofree char *base = ctl_link_base (target.host);
        const char *const fields[] = { "username", "nickname", "position", "email", "locale" };

        json_builder_begin_object (builder);
        json_builder_set_member_name (builder, "server");
        json_builder_add_string_value (builder, base);
        json_builder_set_member_name (builder, "id");
        json_builder_add_string_value (builder, id);
        json_builder_set_member_name (builder, "name");
        json_builder_add_string_value (builder, full);
        for (guint i = 0; i < G_N_ELEMENTS (fields); i++)
            if (mm_json_string (user, fields[i]) != NULL && *mm_json_string (user, fields[i]) != '\0')
            {
                json_builder_set_member_name (builder, fields[i]);
                json_builder_add_string_value (builder, mm_json_string (user, fields[i]));
            }
        json_builder_set_member_name (builder, "bot");
        json_builder_add_boolean_value (builder, json_object_has_member (user, "is_bot")
                                                     && json_object_get_boolean_member (user, "is_bot"));
        json_builder_set_member_name (builder, "deactivated");
        json_builder_add_boolean_value (builder, mm_json_integer (user, "delete_at") != 0);
        if (status != NULL)
        {
            json_builder_set_member_name (builder, "status");
            json_builder_add_string_value (builder, mm_json_string (status, "status"));
            if (mm_json_integer (status, "last_activity_at") > 0)
            {
                json_builder_set_member_name (builder, "last_activity");
                json_builder_add_int_value (builder, mm_json_integer (status, "last_activity_at"));
            }
            if (mm_json_integer (status, "dnd_end_time") > 0)
            {
                json_builder_set_member_name (builder, "dnd_until");
                json_builder_add_int_value (builder, mm_json_integer (status, "dnd_end_time") * 1000);
            }
        }
        if (custom_text != NULL || custom_emoji != NULL)
        {
            json_builder_set_member_name (builder, "custom_status");
            json_builder_add_string_value (builder, custom_text != NULL ? custom_text : "");
            json_builder_set_member_name (builder, "custom_emoji");
            json_builder_add_string_value (builder, custom_emoji != NULL ? custom_emoji : "");
        }
        if (zone != NULL)
        {
            json_builder_set_member_name (builder, "timezone");
            json_builder_add_string_value (builder, zone);
        }
        if (local != NULL)
        {
            json_builder_set_member_name (builder, "local_time");
            json_builder_add_string_value (builder, local);
        }
        json_builder_end_object (builder);
        root = json_builder_get_root (builder);
        json_generator_set_root (generator, root);
        json_generator_set_pretty (generator, TRUE);
        out = json_generator_to_data (generator, NULL);
        printf ("%s\n", out);
    }
    else
    {
        const char *nick = mm_json_string (user, "nickname");
        const char *position = mm_json_string (user, "position");

        ctl_print ("%s (@%s)%s%s%s%s\n", *full != '\0' ? full : name, mm_json_string (user, "username"),
                   nick != NULL && *nick != '\0' ? ", " : "", nick != NULL ? nick : "",
                   mm_json_integer (user, "delete_at") != 0 ? ", deactivated" : "",
                   json_object_has_member (user, "is_bot") && json_object_get_boolean_member (user, "is_bot") ? ", bot" : "");
        if (position != NULL && *position != '\0')
            ctl_print ("Position: %s\n", position);
        if (status != NULL)
            ctl_print ("Status: %s%s%s%s%s\n", mm_json_string (status, "status") != NULL ? mm_json_string (status, "status") : "?",
                       dnd_until != NULL ? " until " : "", dnd_until != NULL ? dnd_until : "",
                       active != NULL ? ", active " : "", active != NULL ? active : "");
        if (custom_text != NULL || custom_emoji != NULL)
        {
            const gboolean emoji = custom_emoji != NULL && *custom_emoji != '\0';
            const gboolean text = custom_text != NULL && *custom_text != '\0';

            ctl_print ("Custom status: %s%s%s%s%s\n", emoji ? ":" : "", emoji ? custom_emoji : "", emoji ? ":" : "",
                       emoji && text ? " " : "", text ? custom_text : "");
        }
        if (zone != NULL)
            ctl_print ("Time zone: %s%s%s\n", zone, local != NULL ? ", now " : "", local != NULL ? local : "");
    }
    ctl_target_free (&target);
    return code;
}

/* --------------------------------------------------------------------------------------------- */

/* The user's own status set: online, away, dnd (until @until_ms, 0 for no end) or offline, NULL to
   leave it; the custom status with @custom and @emoji (until @until_ms), or taken away with @clear.
   With nothing to set, the user's status is told, as who tells it. */
int
ctl_status (const char *state, const char *custom, const char *emoji, gint64 until_ms, gboolean clear,
            const char *server)
{
    ctl_target_t target = { 0 };
    g_autoptr (JsonParser) me_answer = NULL;
    const char *me, *username;
    int code = 0;

    target.host = ctl_server (server);
    if (target.host == NULL)
        return ctl_fail (server != NULL ? "turbomost is not signed in to %s" : "turbomost is signed in to no server%s",
                         server != NULL ? server : "");
    target.token = servers_token_file (target.host);
    me_answer = ctl_call (&target, "GET", "/users/me", NULL);
    me = ctl_object (me_answer) != NULL ? mm_json_string (ctl_object (me_answer), "id") : NULL;
    username = ctl_object (me_answer) != NULL ? mm_json_string (ctl_object (me_answer), "username") : NULL;
    if (me == NULL || username == NULL)
    {
        ctl_target_free (&target);
        return 1;
    }
    if (state != NULL)
    {
        g_autoptr (JsonBuilder) builder = json_builder_new ();
        g_autoptr (JsonGenerator) generator = json_generator_new ();
        g_autoptr (JsonNode) root = NULL;
        g_autofree char *body = NULL;
        g_autofree char *part = g_uri_escape_string (me, NULL, FALSE);
        g_autofree char *path = g_strdup_printf ("/users/%s/status", part);
        g_autoptr (JsonParser) done = NULL;

        json_builder_begin_object (builder);
        json_builder_set_member_name (builder, "user_id");
        json_builder_add_string_value (builder, me);
        json_builder_set_member_name (builder, "status");
        json_builder_add_string_value (builder, state);
        // Do not disturb until a time, in seconds as the server has it
        if (strcmp (state, "dnd") == 0 && until_ms > 0)
        {
            json_builder_set_member_name (builder, "dnd_end_time");
            json_builder_add_int_value (builder, until_ms / 1000);
        }
        json_builder_end_object (builder);
        root = json_builder_get_root (builder);
        json_generator_set_root (generator, root);
        body = json_generator_to_data (generator, NULL);
        done = ctl_call (&target, "PUT", path, body);
        code |= done == NULL;
    }
    if (clear)
    {
        g_autoptr (JsonParser) done = ctl_call (&target, "DELETE", "/users/me/status/custom", NULL);

        code |= done == NULL;
    }
    else if (custom != NULL)
    {
        g_autoptr (JsonBuilder) builder = json_builder_new ();
        g_autoptr (JsonGenerator) generator = json_generator_new ();
        g_autoptr (JsonNode) root = NULL;
        g_autofree char *body = NULL;
        g_autoptr (JsonParser) done = NULL;

        json_builder_begin_object (builder);
        json_builder_set_member_name (builder, "emoji");
        json_builder_add_string_value (builder, emoji != NULL ? emoji : "speech_balloon");
        json_builder_set_member_name (builder, "text");
        json_builder_add_string_value (builder, custom);
        if (until_ms > 0)
        {
            g_autoptr (GDateTime) until = g_date_time_new_from_unix_utc (until_ms / 1000);
            g_autofree char *iso = g_date_time_format (until, "%Y-%m-%dT%H:%M:%SZ");

            json_builder_set_member_name (builder, "duration");
            json_builder_add_string_value (builder, "date_and_time");
            json_builder_set_member_name (builder, "expires_at");
            json_builder_add_string_value (builder, iso);
        }
        json_builder_end_object (builder);
        root = json_builder_get_root (builder);
        json_generator_set_root (generator, root);
        body = json_generator_to_data (generator, NULL);
        done = ctl_call (&target, "PUT", "/users/me/status/custom", body);
        code |= done == NULL;
    }
    // What it is now, set or not
    {
        g_autofree char *who = g_strconcat ("@", username, (char *) NULL);
        g_autofree char *host = g_strdup (target.host);

        ctl_target_free (&target);
        code |= ctl_who (who, host, FALSE);
    }
    return code;
}

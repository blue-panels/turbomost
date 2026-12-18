/* turbomost: what the commands of turbomost ctl share: output, requests, servers and targets. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "private.h"

/* --------------------------------------------------------------------------------------------- */

/* Text that comes from the server, as other people wrote it, printed with no control characters
   but the line ends and tabs: an escape sequence of a message is not to drive the terminal. */
static void ctl_vprint (FILE *out, const char *format, va_list args) G_GNUC_PRINTF (2, 0);

/* --------------------------------------------------------------------------------------------- */

headless_t *ctl_headless = NULL;

/* --------------------------------------------------------------------------------------------- */

void
ctl_target_free (ctl_target_t *target)
{
    g_free (target->host);
    g_free (target->token);
    g_free (target->channel_id);
    g_free (target->root_id);
    g_free (target->post_id);
    g_free (target->title);
}

/* --------------------------------------------------------------------------------------------- */

int
ctl_fail (const char *format, ...)
{
    va_list args;

    fputs ("turbomost ctl: ", stderr);
    va_start (args, format);
    vfprintf (stderr, format, args);
    va_end (args);
    fputc ('\n', stderr);
    return 1;
}

/* --------------------------------------------------------------------------------------------- */

static void
ctl_vprint (FILE *out, const char *format, va_list args)
{
    g_autofree char *text = g_strdup_vprintf (format, args);
    g_autoptr (GString) clean = g_string_new (NULL);

    if (!g_utf8_validate (text, -1, NULL))
    {
        char *valid = g_utf8_make_valid (text, -1);

        g_free (text);
        text = valid;
    }
    for (const char *p = text; *p != '\0'; p = g_utf8_next_char (p))
    {
        const gunichar c = g_utf8_get_char (p);

        if (c == '\n' || c == '\t' || (!g_unichar_iscntrl (c) && g_unichar_type (c) != G_UNICODE_FORMAT)
            || c == 0x200D)  // the joiner of emoji
            g_string_append_unichar (clean, c);
    }
    fputs (clean->str, out);
}

/* --------------------------------------------------------------------------------------------- */

void
ctl_print_to (FILE *out, const char *format, ...)
{
    va_list args;

    va_start (args, format);
    ctl_vprint (out, format, args);
    va_end (args);
}

/* --------------------------------------------------------------------------------------------- */

void
ctl_print (const char *format, ...)
{
    va_list args;

    va_start (args, format);
    ctl_vprint (stdout, format, args);
    va_end (args);
}

/* --------------------------------------------------------------------------------------------- */

/* The JSON of a request to the target's server; NULL with the reason told */
JsonParser *
ctl_call (const ctl_target_t *target, const char *method, const char *path, const char *body)
{
    g_autofree char *why = NULL;
    gboolean passing;
    JsonParser *parser = headless_call (
        ctl_headless, mm_api_request_new (target->host, target->token, method, path, body, NULL), &why, &passing);

    if (parser == NULL)
        (void) ctl_fail ("%s %s: %s", method, path, why != NULL ? why : "failed");
    return parser;
}

/* --------------------------------------------------------------------------------------------- */

JsonObject *
ctl_object (JsonParser *parser)
{
    JsonNode *root = parser != NULL ? json_parser_get_root (parser) : NULL;

    return root != NULL && JSON_NODE_HOLDS_OBJECT (root) ? json_node_get_object (root) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

JsonArray *
ctl_array (JsonParser *parser)
{
    JsonNode *root = parser != NULL ? json_parser_get_root (parser) : NULL;

    return root != NULL && JSON_NODE_HOLDS_ARRAY (root) ? json_node_get_array (root) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* The server signed in to that a link is of: the longest base the link is in */
static char *
ctl_server_of_link (GUri *link)
{
    g_autoptr (GPtrArray) servers = servers_load ();
    const char *found = NULL;
    gsize found_length = 0;

    for (guint i = 0; i < servers->len; i++)
    {
        const char *host = g_ptr_array_index (servers, i);
        g_autoptr (GUri) uri = g_uri_parse (host, G_URI_FLAGS_NONE, NULL);
        g_autofree char *base = NULL;
        gsize length;

        if (uri == NULL || g_uri_get_host (uri) == NULL
            || g_ascii_strcasecmp (g_uri_get_host (uri), g_uri_get_host (link)) != 0
            || g_uri_get_port (uri) != g_uri_get_port (link))
            continue;
        base = g_strdup (g_uri_get_path (uri));
        length = strlen (base);
        while (length != 0 && base[length - 1] == '/')
            base[--length] = '\0';
        if (strncmp (g_uri_get_path (link), base, length) != 0 || g_uri_get_path (link)[length] != '/')
            continue;
        if (found == NULL || length > found_length)
        {
            found = host;
            found_length = length;
        }
    }
    return g_strdup (found);
}

/* --------------------------------------------------------------------------------------------- */

/* The address of a server for links to it: with no "/" at its end */
char *
ctl_link_base (const char *host)
{
    char *base = g_strdup (host);
    gsize length = strlen (base);

    while (length != 0 && base[length - 1] == '/')
        base[--length] = '\0';
    return base;
}

/* --------------------------------------------------------------------------------------------- */

/* The length of the path of a server's address, with no "/" at its end: what comes before the
   team in its links */
static gsize
ctl_base_length (const char *host)
{
    g_autoptr (GUri) uri = g_uri_parse (host, G_URI_FLAGS_NONE, NULL);
    const char *path = uri != NULL ? g_uri_get_path (uri) : "";
    gsize length = strlen (path);

    while (length != 0 && path[length - 1] == '/')
        length--;
    return length;
}

/* --------------------------------------------------------------------------------------------- */

/* The server asked for, else the main one */
char *
ctl_server (const char *asked)
{
    g_autoptr (GPtrArray) servers = servers_load ();

    if (asked == NULL)
        return servers->len != 0 ? g_strdup (g_ptr_array_index (servers, 0)) : NULL;
    for (guint i = 0; i < servers->len; i++)
        if (servers_same (g_ptr_array_index (servers, i), asked))
            return g_strdup (g_ptr_array_index (servers, i));
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* The channel, and the thread, a target names; FALSE with the reason told */
gboolean
ctl_resolve (const char *text, const char *server, const char *team, ctl_target_t *target)
{
    g_autofree char *link_team = NULL;
    g_autofree char *link_named = NULL;

    memset (target, 0, sizeof (*target));
    if (g_str_has_prefix (text, "https://"))
    {
        g_autoptr (GUri) link = g_uri_parse (text, G_URI_FLAGS_NONE, NULL);
        g_auto (GStrv) parts = link != NULL ? g_strsplit (g_uri_get_path (link), "/", -1) : NULL;
        guint count = parts != NULL ? g_strv_length (parts) : 0;
        g_autoptr (JsonParser) post = NULL;
        g_autofree char *path = NULL;
        const char *id, *root;

        if (count != 0 && *parts[count - 1] == '\0')
            count--;
        if (link == NULL)
            return ctl_fail ("%s is not a link", text) == 0;
        target->host = ctl_server_of_link (link);
        if (target->host == NULL)
            return ctl_fail ("%s is not of a server turbomost is signed in to", text) == 0;
        // A link to a channel or to a conversation with a person, as Copy link gives it: that
        // channel, of the team in the link; it is found below as ~NAME or @USER is.
        if (ctl_parse_conversation_link (g_uri_get_path (link) + ctl_base_length (target->host), &link_team,
                                         &link_named))
        {
            text = link_named;
            team = link_team;
        }
        else
        {
            if (count < 2 || strcmp (parts[count - 2], "pl") != 0)
                return ctl_fail ("%s is not a link to a message, a channel or a person", text) == 0;
            target->token = servers_token_file (target->host);
            path = g_strdup_printf ("/posts/%s", parts[count - 1]);
            post = ctl_call (target, "GET", path, NULL);
            if (ctl_object (post) == NULL)
                return FALSE;
            id = mm_json_string (ctl_object (post), "id");
            root = mm_json_string (ctl_object (post), "root_id");
            target->channel_id = g_strdup (mm_json_string (ctl_object (post), "channel_id"));
            target->root_id = g_strdup (root != NULL && *root != '\0' ? root : id);
            target->post_id = g_strdup (id);
            return target->channel_id != NULL && target->root_id != NULL;
        }
    }

    if (target->host == NULL)
        target->host = ctl_server (server);
    if (target->host == NULL)
        return ctl_fail (server != NULL ? "turbomost is not signed in to %s" : "turbomost is signed in to no server%s",
                         server != NULL ? server : "")
            == 0;
    target->token = servers_token_file (target->host);
    target->title = g_strdup (text);

    if (*text == '~' && text[1] != '\0')
    {
        g_autoptr (JsonParser) teams = ctl_call (target, "GET", "/users/me/teams", NULL);
        JsonArray *array = ctl_array (teams);
        g_autoptr (GString) found_in = g_string_new (NULL);  // the teams that have one of the name

        // In each team, or in the one named: one of the name in two teams is not guessed between.
        for (guint i = 0; array != NULL && i < json_array_get_length (array); i++)
        {
            JsonObject *each = json_array_get_object_element (array, i);
            const char *id = mm_json_string (each, "id");
            g_autofree char *team_part = NULL;
            g_autofree char *name_part = NULL;
            g_autofree char *path = NULL;
            g_autoptr (JsonParser) channel = NULL;

            // A link names the team by its address only; --team by that or as people see it.
            if (id == NULL || (team != NULL && g_strcmp0 (mm_json_string (each, "name"), team) != 0
                               && (link_team != NULL
                                   || g_strcmp0 (mm_json_string (each, "display_name"), team) != 0)))
                continue;
            team_part = g_uri_escape_string (id, NULL, FALSE);
            name_part = g_uri_escape_string (text + 1, NULL, FALSE);
            path = g_strdup_printf ("/teams/%s/channels/name/%s", team_part, name_part);
            // Only "not found" lets it look on: a team not looked into may have one of the name.
            {
                http_response_t *response = headless_request (
                    ctl_headless, mm_api_request_new (target->host, target->token, "GET", path, NULL, NULL));
                const gboolean none = response != NULL && response->state == HTTP_STATE_COMPLETE
                    && response->status == 404;

                if (!none)
                    channel = response != NULL ? mm_json_response (response, NULL) : NULL;
                if (!none && channel == NULL)
                {
                    g_autofree char *summary = response != NULL ? mm_api_response_summary (response) : NULL;

                    g_clear_pointer (&response, http_response_free);
                    return ctl_fail ("%s: %s", path, summary != NULL ? summary : "no answer") == 0;
                }
                g_clear_pointer (&response, http_response_free);
            }
            if (ctl_object (channel) != NULL && mm_json_string (ctl_object (channel), "id") != NULL)
            {
                g_string_append_printf (found_in, "%s%s", found_in->len != 0 ? ", " : "",
                                        mm_json_string (each, "name") != NULL ? mm_json_string (each, "name") : id);
                if (target->channel_id == NULL)
                    target->channel_id = g_strdup (mm_json_string (ctl_object (channel), "id"));
            }
        }
        if (strchr (found_in->str, ',') != NULL)
            return ctl_fail ("%s is in more than one team (%s): give --team", text, found_in->str) == 0;
        if (target->channel_id != NULL)
            return TRUE;
        return array != NULL && ctl_fail ("there is no channel %s%s%s", text, team != NULL ? " in " : "",
                                          team != NULL ? team : "") == 0;
    }
    if (*text == '@' && text[1] != '\0')
    {
        g_autofree char *name = g_uri_escape_string (text + 1, NULL, FALSE);
        g_autofree char *path = g_strdup_printf ("/users/username/%s", name);
        g_autoptr (JsonParser) user = ctl_call (target, "GET", path, NULL);
        g_autoptr (JsonParser) me = user != NULL ? ctl_call (target, "GET", "/users/me", NULL) : NULL;
        g_autofree char *body = NULL;
        g_autoptr (JsonParser) direct = NULL;

        if (ctl_object (user) == NULL || ctl_object (me) == NULL)
            return FALSE;
        body = mm_json_direct_body (mm_json_string (ctl_object (me), "id"), mm_json_string (ctl_object (user), "id"));
        direct = ctl_call (target, "POST", "/channels/direct", body);
        if (ctl_object (direct) == NULL)
            return FALSE;
        target->channel_id = g_strdup (mm_json_string (ctl_object (direct), "id"));
        return target->channel_id != NULL;
    }
    return ctl_fail ("%s: a link, ~channel or @user", text) == 0;
}

/* --------------------------------------------------------------------------------------------- */

/* The name of a channel as people know it: its display name, or @someone for a conversation with a
   person, which has none */
char *
ctl_channel_title (const ctl_target_t *target, JsonObject *channel)
{
    const char *display = channel != NULL ? mm_json_string (channel, "display_name") : NULL;
    const char *name = channel != NULL ? mm_json_string (channel, "name") : NULL;
    const char *type = channel != NULL ? mm_json_string (channel, "type") : NULL;

    if (display != NULL && *display != '\0')
        return g_strdup (display);
    if (g_strcmp0 (type, "D") == 0 && name != NULL && strstr (name, "__") != NULL)
    {
        g_auto (GStrv) ids = g_strsplit (name, "__", 2);
        g_autoptr (JsonParser) me = ctl_call (target, "GET", "/users/me", NULL);
        const char *mine = ctl_object (me) != NULL ? mm_json_string (ctl_object (me), "id") : NULL;
        // The other one, or oneself in the conversation with oneself
        const char *other = g_strcmp0 (ids[0], mine) == 0 ? ids[1] : ids[0];
        g_autofree char *path = g_strdup_printf ("/users/%s", other);
        g_autoptr (JsonParser) user = ctl_call (target, "GET", path, NULL);
        const char *username = ctl_object (user) != NULL ? mm_json_string (ctl_object (user), "username") : NULL;

        if (username != NULL)
            return g_strdup_printf ("@%s", username);
    }
    return g_strdup (name != NULL ? name : "?");
}

/* --------------------------------------------------------------------------------------------- */

/* "Mikhail D. (@mikhail)" of each ID */
GHashTable *
ctl_people (const ctl_target_t *target, const GPtrArray *posts)
{
    GHashTable *names = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
    g_autoptr (GPtrArray) ids = g_ptr_array_new_with_free_func (g_free);
    g_autofree char *body = NULL;
    g_autoptr (JsonParser) users = NULL;
    JsonArray *array;

    for (guint i = 0; i < posts->len; i++)
    {
        const post_t *post = g_ptr_array_index ((GPtrArray *) posts, i);

        if (post->user_id != NULL && !g_hash_table_contains (names, post->user_id))
        {
            g_hash_table_insert (names, g_strdup (post->user_id), g_strdup (post->user_id));
            g_ptr_array_add (ids, g_strdup (post->user_id));
        }
    }
    if (ids->len == 0)
        return names;
    body = mm_json_ids_body (ids);
    users = ctl_call (target, "POST", "/users/ids", body);
    array = ctl_array (users);
    for (guint i = 0; array != NULL && i < json_array_get_length (array); i++)
    {
        JsonObject *user = json_array_get_object_element (array, i);
        const char *id = mm_json_string (user, "id");
        const char *name = mm_json_string (user, "username");
        const char *first = mm_json_string (user, "first_name");
        const char *last = mm_json_string (user, "last_name");
        g_autofree char *full = g_strstrip (g_strdup_printf ("%s %s", first != NULL ? first : "", last != NULL ? last : ""));

        if (id == NULL || name == NULL)
            continue;
        g_hash_table_replace (names, g_strdup (id),
                              *full != '\0' ? g_strdup_printf ("%s (@%s)", full, name) : g_strdup_printf ("@%s", name));
    }
    return names;
}

/* --------------------------------------------------------------------------------------------- */

char *
ctl_size (gint64 size)
{
    return size >= 1024 * 1024 ? g_strdup_printf ("%.1f MB", (double) size / 1024 / 1024)
        : size >= 1024         ? g_strdup_printf ("%.0f kB", (double) size / 1024)
                               : g_strdup_printf ("%" G_GINT64_FORMAT " bytes", size);
}

/* --------------------------------------------------------------------------------------------- */

char *
ctl_time (gint64 ms)
{
    g_autoptr (GDateTime) utc = g_date_time_new_from_unix_utc (ms / 1000);
    g_autoptr (GDateTime) local = g_date_time_to_local (utc);

    return g_date_time_format (local, "%d.%m %H:%M");
}

/* --------------------------------------------------------------------------------------------- */

/* The text of the message: --text, else what comes on stdin */
char *
ctl_text (const char *given)
{
    g_autoptr (GString) text = g_string_new (given);
    char buffer[4096];
    size_t n;

    if (given == NULL)
    {
        while ((n = fread (buffer, 1, sizeof (buffer), stdin)) > 0)
            g_string_append_len (text, buffer, (gssize) n);
        // A part is not the text: it is not sent or kept.
        if (ferror (stdin))
        {
            (void) ctl_fail ("stdin could not be read");
            return NULL;
        }
    }
    // The line end of a file is not a line of the message.
    while (text->len != 0 && (text->str[text->len - 1] == '\n' || text->str[text->len - 1] == '\r'))
        g_string_truncate (text, text->len - 1);
    if (!g_utf8_validate (text->str, (gssize) text->len, NULL))
    {
        (void) ctl_fail ("the text is not UTF-8");
        return NULL;
    }
    return g_string_free (g_steal_pointer (&text), FALSE);
}

/* --------------------------------------------------------------------------------------------- */

/* The name of a channel, from the server once for each */
const char *
ctl_channel_name (const ctl_target_t *target, GHashTable *names, const char *id)
{
    const char *name = g_hash_table_lookup (names, id);

    if (name == NULL)
    {
        g_autofree char *path = g_strdup_printf ("/channels/%s", id);
        g_autofree char *why = NULL;
        gboolean passing;
        g_autoptr (JsonParser) channel = headless_call (
            ctl_headless, mm_api_request_new (target->host, target->token, "GET", path, NULL, NULL), &why, &passing);

        g_hash_table_insert (names, g_strdup (id),
                             ctl_object (channel) != NULL ? ctl_channel_title (target, ctl_object (channel)) : g_strdup (id));
        name = g_hash_table_lookup (names, id);
    }
    return name;
}

/* --------------------------------------------------------------------------------------------- */

/* The ID of the user signed in to the target's server; NULL with the reason told */
char *
ctl_me (const ctl_target_t *target)
{
    g_autoptr (JsonParser) me = ctl_call (target, "GET", "/users/me", NULL);
    const char *id = ctl_object (me) != NULL ? mm_json_string (ctl_object (me), "id") : NULL;

    return g_strdup (id);
}

/* --------------------------------------------------------------------------------------------- */

static void
ctl_thread_free (gpointer thread)
{
    if (thread != NULL)
        g_ptr_array_unref (thread);
}

/* --------------------------------------------------------------------------------------------- */

static void
ctl_server_free (gpointer data)
{
    ctl_server_t *server = data;

    ctl_target_free (&server->target);
    g_free (server->base);
    g_free (server->me);
    g_hash_table_unref (server->names);
    g_hash_table_unref (server->threads);
    if (server->people != NULL)
        g_hash_table_unref (server->people);
    g_clear_object (&server->user);
    g_clear_object (&server->teams);
    g_free (server);
}

/* --------------------------------------------------------------------------------------------- */

/* The servers asked for, each with the user and the teams: NULL with the reason told for a server
   not signed in to; @failed counts those that did not answer */
GPtrArray *
ctl_servers_open (const char *server, int *failed)
{
    g_autoptr (GPtrArray) hosts = servers_load ();
    GPtrArray *servers = g_ptr_array_new_with_free_func (ctl_server_free);

    for (guint k = 0; k < hosts->len; k++)
    {
        ctl_server_t *each;

        if (server != NULL && !servers_same (g_ptr_array_index (hosts, k), server))
            continue;
        each = g_new0 (ctl_server_t, 1);
        each->target.host = g_strdup (g_ptr_array_index (hosts, k));
        each->target.token = servers_token_file (each->target.host);
        each->base = ctl_link_base (each->target.host);
        each->names = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
        each->threads = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, ctl_thread_free);
        each->user = ctl_call (&each->target, "GET", "/users/me", NULL);
        each->me = ctl_object (each->user) != NULL ? g_strdup (mm_json_string (ctl_object (each->user), "id")) : NULL;
        each->teams = each->me != NULL ? ctl_call (&each->target, "GET", "/users/me/teams", NULL) : NULL;
        if (each->me == NULL || ctl_array (each->teams) == NULL)
        {
            (*failed)++;
            ctl_server_free (each);
            continue;
        }
        g_ptr_array_add (servers, each);
    }
    if (server != NULL && servers->len == 0 && *failed == 0)
    {
        (void) ctl_fail ("turbomost is not signed in to %s", server);
        g_clear_pointer (&servers, g_ptr_array_unref);
    }
    return servers;
}

/* --------------------------------------------------------------------------------------------- */

/* A request of what a server may not have, as threads with no collapsed threads: its JSON, NULL for
   none; @failed set when it is a failure and not that */
JsonParser *
ctl_call_optional (const ctl_target_t *target, const char *path, gboolean *failed)
{
    http_response_t *response =
        headless_request (ctl_headless, mm_api_request_new (target->host, target->token, "GET", path, NULL, NULL));
    const gboolean done = response != NULL && response->state == HTTP_STATE_COMPLETE;
    const int status = done ? response->status : 0;
    JsonParser *parser = done && status == 200 ? mm_json_response (response, NULL) : NULL;

    *failed = parser == NULL && status != 403 && status != 404 && status != 501;
    if (*failed)
        (void) ctl_fail ("GET %s: %s", path, done ? "not understood" : "no answer");
    g_clear_pointer (&response, http_response_free);
    return parser;
}

/* --------------------------------------------------------------------------------------------- */

void
ctl_unread_free (gpointer data)
{
    ctl_unread_t *u = data;

    g_free (u->server);
    g_free (u->name);
    g_free (u->channel_id);
    g_free (u->link);
    g_free (u->text);
    g_free (u->author_id);
    g_free (u->author);
    g_free (u);
}

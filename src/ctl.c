/* turbomost: turbomost ctl, the conversations from the command line. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <stdio.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <string.h>

#include <glib/gstdio.h>

#include "lib/global.h"
#include "lib/mcconfig.h"

#include "attachment.h"
#include "ctl.h"
#include "drafts.h"
#include "headless.h"
#include "mm/api.h"
#include "mm/json.h"
#include "net/http-body.h"
#include "net/ws-worker.h"
#include "lib/tty/key.h"
#include "scheduled-queue.h"
#include "servers.h"

#define CTL_LIMIT 30  // the messages of a channel read at once
#define CTL_USAGE                                                                                  \
    "Usage: turbomost ctl COMMAND ...\n"                                                           \
    "  read TARGET [--limit N] [--files] [--json]\n"                                               \
    "  draft TARGET [--file PATH]... [--text TEXT]   (the text, else from stdin)\n"                \
    "  schedule TARGET --at WHEN [--file PATH]... [--text TEXT]\n"                                 \
    "  scheduled [--server HOST] [--json]       (with their IDs; JSON with the whole text)\n"      \
    "  reschedule ID [--at WHEN] [--text TEXT] [--server HOST]\n"                                \
    "  unschedule ID [--server HOST]\n"                                                          \
    "  react LINK EMOJI [--remove]              (EMOJI: eyes, :white_check_mark: or the emoji)\n"  \
    "  send TARGET [--file PATH]... [--text TEXT] [--yes]   (no --yes, no terminal: kept as a draft)\n" \
    "  edit LINK [--text TEXT]                  (your own message)\n"                             \
    "  mentions [--since SINCE] [--limit N] [--server HOST] [--json]   (1d by default)\n"            \
    "  search \"TERMS\" [--since SINCE] [--limit N] [--server HOST] [--json]   (as in Mattermost)\n"  \
    "  unread [--server HOST] [--json]          (channels and threads; nothing is marked read)\n"   \
    "  threads [--unread] [--limit N] [--server HOST] [--json]   (the threads you follow)\n"          \
    "  who @USER [--server HOST] [--json]       (name, position, status, time zone)\n"             \
    "  status [online|away|dnd|offline] [--custom TEXT [--emoji EMOJI]] [--until WHEN] [--clear]\n"  \
    "  watch [--mentions] [--until WHEN] [--server HOST] [--json]   (as they come; a line each)\n"   \
    "  mark-read TARGET                         (a link to a message: its thread if replies are\n"  \
    "                                           collapsed, else its whole channel)\n"               \
    "TARGET: https://host/team/pl/POST_ID (its thread), https://host/team/channels/NAME,\n"            \
    "        https://host/team/messages/@USER, ~channel or @user [--server HOST] [--team NAME]\n"    \
    "SINCE: 30m, 2h, 1d, DD.MM, DD.MM.YYYY, YYYY-MM-DD\n"                                         \
    "WHEN: HH:MM, DD.MM HH:MM, DD.MM.YYYY HH:MM, YYYY-MM-DD HH:MM, tomorrow HH:MM, +15m, +2h, +1d\n"

/* Where a command reads or writes */
typedef struct
{
    char *host;
    char *token;
    char *channel_id;
    char *root_id;  // of the thread, NULL for the channel
    char *post_id;  // of the message a link leads to, NULL for another target
    char *title;    // "~it-office", "@anna"
} ctl_target_t;

static headless_t *ctl_headless = NULL;

/* --------------------------------------------------------------------------------------------- */

static void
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

static int
ctl_fail (const char *format, ...) G_GNUC_PRINTF (1, 2);

static int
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

/* Text that comes from the server, as other people wrote it, printed with no control characters
   but the line ends and tabs: an escape sequence of a message is not to drive the terminal. */
static void ctl_vprint (FILE *out, const char *format, va_list args) G_GNUC_PRINTF (2, 0);
static void ctl_print_to (FILE *out, const char *format, ...) G_GNUC_PRINTF (2, 3);
static void ctl_print (const char *format, ...) G_GNUC_PRINTF (1, 2);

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

static void
ctl_print_to (FILE *out, const char *format, ...)
{
    va_list args;

    va_start (args, format);
    ctl_vprint (out, format, args);
    va_end (args);
}

/* --------------------------------------------------------------------------------------------- */

static void
ctl_print (const char *format, ...)
{
    va_list args;

    va_start (args, format);
    ctl_vprint (stdout, format, args);
    va_end (args);
}

/* --------------------------------------------------------------------------------------------- */

/* The JSON of a request to the target's server; NULL with the reason told */
static JsonParser *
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

static JsonObject *
ctl_object (JsonParser *parser)
{
    JsonNode *root = parser != NULL ? json_parser_get_root (parser) : NULL;

    return root != NULL && JSON_NODE_HOLDS_OBJECT (root) ? json_node_get_object (root) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

static JsonArray *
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
static char *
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
static char *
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
static gboolean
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
static char *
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
static GHashTable *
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

static gint
ctl_post_order (gconstpointer a, gconstpointer b)
{
    const post_t *one = *(const post_t *const *) a;
    const post_t *other = *(const post_t *const *) b;

    return one->time_ms < other->time_ms ? -1 : one->time_ms > other->time_ms ? 1 : 0;
}

/* --------------------------------------------------------------------------------------------- */

/* A file of a message in the cache of turbomost, as the screen keeps them; NULL if it did not come */
static char *
ctl_download (const ctl_target_t *target, const post_file_t *file)
{
    g_autofree char *path = attachment_cache_path (file);
    g_autofree char *where = NULL;
    http_response_t *response;
    gboolean saved;

    if (path == NULL)
        return NULL;
    if (g_file_test (path, G_FILE_TEST_EXISTS))
        return g_steal_pointer (&path);
    where = g_strdup_printf ("/files/%s", file->id);
    response = headless_request (ctl_headless, mm_api_file_request (target->host, target->token, where, NULL, NULL));
    saved = response != NULL && response->state == HTTP_STATE_COMPLETE && response->status >= 200
        && response->status < 300 && http_body_save (response->body, path, TRUE, NULL);
    g_clear_pointer (&response, http_response_free);
    return saved ? g_steal_pointer (&path) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

static char *
ctl_size (gint64 size)
{
    return size >= 1024 * 1024 ? g_strdup_printf ("%.1f MB", (double) size / 1024 / 1024)
        : size >= 1024         ? g_strdup_printf ("%.0f kB", (double) size / 1024)
                               : g_strdup_printf ("%" G_GINT64_FORMAT " bytes", size);
}

/* --------------------------------------------------------------------------------------------- */

static char *
ctl_time (gint64 ms)
{
    g_autoptr (GDateTime) utc = g_date_time_new_from_unix_utc (ms / 1000);
    g_autoptr (GDateTime) local = g_date_time_to_local (utc);

    return g_date_time_format (local, "%d.%m %H:%M");
}

/* --------------------------------------------------------------------------------------------- */

static int
ctl_read (const ctl_target_t *target, const char *text, const char *server, const char *team, int limit,
          gboolean files, gboolean json)
{
    g_autofree char *path = target->root_id != NULL
        ? g_strdup_printf ("/posts/%s/thread", target->root_id)
        : g_strdup_printf ("/channels/%s/posts?page=0&per_page=%d", target->channel_id, limit);
    g_autofree char *channel_path = g_strdup_printf ("/channels/%s", target->channel_id);
    g_autoptr (JsonParser) answer = ctl_call (target, "GET", path, NULL);
    g_autoptr (JsonParser) channel = answer != NULL ? ctl_call (target, "GET", channel_path, NULL) : NULL;
    g_autoptr (GPtrArray) posts = NULL;
    g_autoptr (GHashTable) people = NULL;
    g_autoptr (GError) error = NULL;
    g_autofree char *name = NULL;
    guint missing = 0;  // files asked for that did not come

    if (answer == NULL)
        return 1;
    posts = mm_json_posts (json_parser_get_root (answer), &error);
    if (posts == NULL)
        return ctl_fail ("%s: %s", path, error != NULL ? error->message : "not understood");
    g_ptr_array_sort (posts, ctl_post_order);
    people = ctl_people (target, posts);
    name = ctl_object (channel) != NULL ? ctl_channel_title (target, ctl_object (channel)) : g_strdup (target->channel_id);

    if (json)
    {
        g_autofree char *base = ctl_link_base (target->host);
        g_autoptr (JsonBuilder) builder = json_builder_new ();
        g_autoptr (JsonGenerator) generator = json_generator_new ();
        g_autoptr (JsonNode) root = NULL;
        g_autofree char *out = NULL;

        json_builder_begin_object (builder);
        json_builder_set_member_name (builder, "server");
        json_builder_add_string_value (builder, target->host);
        json_builder_set_member_name (builder, "channel_id");
        json_builder_add_string_value (builder, target->channel_id);
        json_builder_set_member_name (builder, "channel");
        json_builder_add_string_value (builder, name);
        if (target->root_id != NULL)
        {
            json_builder_set_member_name (builder, "root_id");
            json_builder_add_string_value (builder, target->root_id);
        }
        json_builder_set_member_name (builder, "posts");
        json_builder_begin_array (builder);
        for (guint i = 0; i < posts->len; i++)
        {
            const post_t *post = g_ptr_array_index (posts, i);
            g_autofree char *whole = post_whole_text (post);

            g_autofree char *link = g_strdup_printf ("%s/_redirect/pl/%s", base, post->id);

            json_builder_begin_object (builder);
            json_builder_set_member_name (builder, "id");
            json_builder_add_string_value (builder, post->id);
            json_builder_set_member_name (builder, "link");
            json_builder_add_string_value (builder, link);
            json_builder_set_member_name (builder, "author");
            json_builder_add_string_value (builder, post->named ? post->author
                                                                : g_hash_table_lookup (people, post->user_id));
            json_builder_set_member_name (builder, "time");
            json_builder_add_int_value (builder, post->time_ms);
            if (post->root_id != NULL)
            {
                json_builder_set_member_name (builder, "root_id");
                json_builder_add_string_value (builder, post->root_id);
            }
            json_builder_set_member_name (builder, "text");
            json_builder_add_string_value (builder, whole);
            json_builder_set_member_name (builder, "files");
            json_builder_begin_array (builder);
            for (guint j = 0; post->files != NULL && j < post->files->len; j++)
            {
                const post_file_t *file = g_ptr_array_index (post->files, j);
                g_autofree char *local = files && file->id != NULL ? ctl_download (target, file) : NULL;

                missing += files && local == NULL;
                json_builder_begin_object (builder);
                json_builder_set_member_name (builder, "name");
                json_builder_add_string_value (builder, file->name);
                json_builder_set_member_name (builder, "size");
                json_builder_add_int_value (builder, file->size);
                if (local != NULL)
                {
                    json_builder_set_member_name (builder, "path");
                    json_builder_add_string_value (builder, local);
                }
                json_builder_end_object (builder);
            }
            json_builder_end_array (builder);
            // Each one, as the server has them: the name and who
            json_builder_set_member_name (builder, "reactions");
            json_builder_begin_array (builder);
            for (guint j = 0; post->reactions != NULL && j < post->reactions->len; j++)
            {
                const post_reaction_t *reaction = g_ptr_array_index (post->reactions, j);

                json_builder_begin_object (builder);
                json_builder_set_member_name (builder, "name");
                json_builder_add_string_value (builder, reaction->name);
                json_builder_set_member_name (builder, "user");
                json_builder_add_string_value (builder, g_hash_table_lookup (people, reaction->user_id) != NULL
                                                            ? g_hash_table_lookup (people, reaction->user_id)
                                                            : reaction->user_id);
                json_builder_end_object (builder);
            }
            json_builder_end_array (builder);
            json_builder_end_object (builder);
        }
        json_builder_end_array (builder);
        json_builder_end_object (builder);
        root = json_builder_get_root (builder);
        json_generator_set_root (generator, root);
        json_generator_set_pretty (generator, TRUE);
        out = json_generator_to_data (generator, NULL);
        puts (out);
        if (missing != 0)
            return ctl_fail ("%u of the files did not come", missing);
        return 0;
    }

    g_autofree char *base = ctl_link_base (target->host);

    ctl_print ("# %s · %s%s\n\n", name, base, target->root_id != NULL ? " · thread" : "");
    for (guint i = 0; i < posts->len; i++)
    {
        const post_t *post = g_ptr_array_index (posts, i);
        g_autofree char *when = ctl_time (post->time_ms);
        g_autofree char *whole = post_whole_text (post);
        const char *author = post->named ? post->author : g_hash_table_lookup (people, post->user_id);

        // Each with its link, for react and edit; in a channel the replies of threads lead to their
        // thread too.
        if (target->root_id == NULL && post->root_id != NULL)
            ctl_print ("%s %s  %s/_redirect/pl/%s (reply in the thread %s/_redirect/pl/%s)\n",
                       author != NULL ? author : "?", when, base, post->id, base, post->root_id);
        else
            ctl_print ("%s %s  %s/_redirect/pl/%s\n", author != NULL ? author : "?", when, base, post->id);
        if (*whole != '\0')
            ctl_print ("%s\n", whole);
        for (guint j = 0; post->files != NULL && j < post->files->len; j++)
        {
            const post_file_t *file = g_ptr_array_index (post->files, j);
            g_autofree char *size = ctl_size (file->size);
            g_autofree char *local = files && file->id != NULL ? ctl_download (target, file) : NULL;

            missing += files && local == NULL;
            if (local != NULL)
                ctl_print ("[file: %s, %s, %s]\n", file->name, size, local);
            else
                ctl_print ("[file: %s, %s%s]\n", file->name, size, files ? ", not downloaded" : "");
        }
        if (post->reactions != NULL && post->reactions->len != 0)
        {
            g_autoptr (GString) line = g_string_new ("[reactions:");
            g_autoptr (GHashTable) counts = g_hash_table_new (g_str_hash, g_str_equal);
            g_autoptr (GPtrArray) order = g_ptr_array_new ();

            for (guint j = 0; j < post->reactions->len; j++)
            {
                const post_reaction_t *reaction = g_ptr_array_index (post->reactions, j);
                const gpointer found = g_hash_table_lookup (counts, reaction->name);
                const guint count = GPOINTER_TO_UINT (found);

                if (count == 0)
                    g_ptr_array_add (order, reaction->name);
                g_hash_table_insert (counts, reaction->name, GUINT_TO_POINTER (count + 1));
            }
            for (guint j = 0; j < order->len; j++)
            {
                const gpointer found = g_hash_table_lookup (counts, g_ptr_array_index (order, j));

                g_string_append_printf (line, " :%s: %u", (const char *) g_ptr_array_index (order, j),
                                        GPOINTER_TO_UINT (found));
            }
            ctl_print ("%s]\n", line->str);
        }
        putchar ('\n');
    }
    // As it was read, the server and the team chosen too, each quoted for the shell
    {
        g_autofree char *quoted = g_shell_quote (text);
        g_autofree char *quoted_server = server != NULL && *text != 'h' ? g_shell_quote (server) : NULL;
        g_autofree char *quoted_team = team != NULL && *text == '~' ? g_shell_quote (team) : NULL;

        ctl_print ("Reply: turbomost ctl draft %s%s%s%s%s\n", quoted, quoted_server != NULL ? " --server " : "",
                   quoted_server != NULL ? quoted_server : "", quoted_team != NULL ? " --team " : "",
                   quoted_team != NULL ? quoted_team : "");
    }
    if (missing != 0)
        return ctl_fail ("%u of the files did not come", missing);
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

/* The text of the message: --text, else what comes on stdin */
static char *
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

/* The files to be sent, read once as turbomost takes them (post_file_t): what is sent or kept is
   what was looked at; NULL with the reason told */
static GPtrArray *
ctl_read_files (char **paths)
{
    g_autoptr (GPtrArray) files = g_ptr_array_new_with_free_func (post_file_free);

    for (char **path = paths; path != NULL && *path != NULL; path++)
    {
        g_autoptr (GError) error = NULL;
        post_file_t *file = attachment_read (*path, &error);

        if (file == NULL)
        {
            (void) ctl_fail ("%s: %s", *path, error != NULL ? error->message : "not read");
            return NULL;
        }
        g_ptr_array_add (files, file);
    }
    return g_steal_pointer (&files);
}

/* --------------------------------------------------------------------------------------------- */

/* The reply, with its files, where the composer of turbomost takes it */
/* With @replace in place of one there, else only where there is none */
static gboolean
ctl_put_draft (const ctl_target_t *target, const char *text, const GPtrArray *files, gboolean replace)
{
    g_autoptr (GError) error = NULL;

    if (drafts_put (target->host, target->channel_id, target->root_id, text, files, replace, &error))
        return TRUE;
    if (!replace && g_error_matches (error, G_FILE_ERROR, G_FILE_ERROR_EXIST))
        return ctl_fail ("Not sent: no --yes; and not kept, a prepared reply is waiting there already") == 0;
    return ctl_fail ("the reply could not be written: %s", error != NULL ? error->message : "?") == 0;
}

/* --------------------------------------------------------------------------------------------- */

static int
ctl_draft (const ctl_target_t *target, char **paths, const char *given)
{
    g_autoptr (GPtrArray) files = ctl_read_files (paths);
    g_autofree char *text = NULL;
    g_autofree char *path = NULL;

    if (files == NULL)
        return 1;
    text = ctl_text (given);
    if (text == NULL)
        return 1;
    if (*text == '\0' && files->len == 0)
        return ctl_fail ("there is no text: give --text or write it to stdin");
    if (!ctl_put_draft (target, text, files, TRUE))
        return 1;
    path = drafts_path (target->host, target->channel_id, target->root_id);
    printf ("Prepared: %s\nturbomost puts it in the composer when you open the %s.\n", path,
            target->root_id != NULL ? "thread" : "channel");
    return 0;
}

/* --------------------------------------------------------------------------------------------- */


/* --------------------------------------------------------------------------------------------- */

/* The files of a message (post_file_t, read) uploaded to its channel: their IDs; NULL with the
   reason told */
static GPtrArray *
ctl_upload (const ctl_target_t *target, const GPtrArray *files)
{
    g_autoptr (GPtrArray) ids = g_ptr_array_new_with_free_func (g_free);

    for (guint i = 0; files != NULL && i < files->len; i++)
    {
        const post_file_t *file = g_ptr_array_index ((GPtrArray *) files, i);
        g_autofree char *why = NULL;
        gboolean passing;
        char *id = headless_upload_data (ctl_headless, target->host, target->token, target->channel_id, file->name,
                                         file->data, &why, &passing);

        if (id == NULL)
        {
            (void) ctl_fail ("%s: %s", file->name, why != NULL ? why : "not sent");
            return NULL;
        }
        g_ptr_array_add (ids, id);
    }
    return g_steal_pointer (&ids);
}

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

static int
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

/* The name of a channel, from the server once for each */
static const char *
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

static int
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

/* The ID of the user signed in to the target's server; NULL with the reason told */
static char *
ctl_me (const ctl_target_t *target)
{
    g_autoptr (JsonParser) me = ctl_call (target, "GET", "/users/me", NULL);
    const char *id = ctl_object (me) != NULL ? mm_json_string (ctl_object (me), "id") : NULL;

    return g_strdup (id);
}

/* --------------------------------------------------------------------------------------------- */

/* A reaction of the user on the message of a link, or with @remove that one taken away */
static int
ctl_react (const ctl_target_t *target, const char *emoji, gboolean remove)
{
    g_autofree char *name = ctl_emoji_name (emoji);
    g_autofree char *me = NULL;
    g_autoptr (JsonParser) done = NULL;

    if (target->post_id == NULL)
        return ctl_fail ("react takes a link to a message: https://host/team/pl/ID, as read prints");
    if (name == NULL)
        return ctl_fail ("%s is not an emoji: give its name, as eyes or :white_check_mark:, or the emoji itself",
                         emoji);
    me = ctl_me (target);
    if (me == NULL)
        return 1;
    if (remove)
    {
        g_autofree char *user = g_uri_escape_string (me, NULL, FALSE);
        g_autofree char *post = g_uri_escape_string (target->post_id, NULL, FALSE);
        g_autofree char *part = g_uri_escape_string (name, NULL, FALSE);
        g_autofree char *path = g_strdup_printf ("/users/%s/posts/%s/reactions/%s", user, post, part);

        done = ctl_call (target, "DELETE", path, NULL);
    }
    else
    {
        g_autoptr (JsonBuilder) builder = json_builder_new ();
        g_autoptr (JsonGenerator) generator = json_generator_new ();
        g_autoptr (JsonNode) root = NULL;
        g_autofree char *body = NULL;

        json_builder_begin_object (builder);
        json_builder_set_member_name (builder, "user_id");
        json_builder_add_string_value (builder, me);
        json_builder_set_member_name (builder, "post_id");
        json_builder_add_string_value (builder, target->post_id);
        json_builder_set_member_name (builder, "emoji_name");
        json_builder_add_string_value (builder, name);
        json_builder_end_object (builder);
        root = json_builder_get_root (builder);
        json_generator_set_root (generator, root);
        body = json_generator_to_data (generator, NULL);
        done = ctl_call (target, "POST", "/reactions", body);
    }
    if (done == NULL)
        return 1;
    printf (remove ? "Took :%s: away.\n" : "Put :%s: on it.\n", name);
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

/* Whether the user at the terminal says to send it: where it goes and what, and y. FALSE with no
   terminal, as for an agent, which is not asked. */
static gboolean
ctl_confirm (const ctl_target_t *target, const char *text, char **paths)
{
    g_autofree char *path = g_strdup_printf ("/channels/%s", target->channel_id);
    g_autoptr (JsonParser) channel = NULL;
    g_autofree char *name = NULL;
    g_autofree char *base = ctl_link_base (target->host);
    g_autofree char *answer = NULL;
    size_t size = 0;
    FILE *tty;
    int fd;

    if (!isatty (STDERR_FILENO))
        return FALSE;
    fd = open ("/dev/tty", O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return FALSE;
    tty = fdopen (fd, "r+");
    if (tty == NULL)
    {
        close (fd);
        return FALSE;
    }
    channel = ctl_call (target, "GET", path, NULL);
    // What was given, ~channel or @user, first: the name of a person is not guessed from the channel.
    if (target->title != NULL)
    {
        const char *team = ctl_object (channel) != NULL ? mm_json_string (ctl_object (channel), "team_id") : NULL;
        g_autofree char *team_path = team != NULL && *team != '\0' ? g_strdup_printf ("/teams/%s", team) : NULL;
        g_autoptr (JsonParser) found = team_path != NULL ? ctl_call (target, "GET", team_path, NULL) : NULL;
        const char *team_name = ctl_object (found) != NULL ? mm_json_string (ctl_object (found), "name") : NULL;

        // One name may be in two teams: the team is told too.
        name = team_name != NULL ? g_strdup_printf ("%s in the team %s", target->title, team_name)
                                 : g_strdup (target->title);
    }
    else if (ctl_object (channel) != NULL && g_strcmp0 (mm_json_string (ctl_object (channel), "type"), "D") != 0)
        name = ctl_channel_title (target, ctl_object (channel));
    else
        name = g_strdup_printf ("the channel %s", target->channel_id);
    // What the server and the text say, with no control characters: they cannot change what is shown.
    if (target->root_id != NULL)
        ctl_print_to (tty, "To %s, in the thread %s/_redirect/pl/%s:\n%s\n", name, base, target->root_id, text);
    else
        ctl_print_to (tty, "To %s, %s:\n%s\n", name, base, text);
    for (char **each = paths; each != NULL && *each != NULL; each++)
        ctl_print_to (tty, "[file: %s]\n", *each);
    fprintf (tty, "Send it? [y/N] ");
    fflush (tty);
    // The whole line, however long: a part of it is not the answer
    if (getline (&answer, &size, tty) < 0)
        g_clear_pointer (&answer, free);
    fclose (tty);
    if (answer == NULL)
        return FALSE;
    g_strstrip (answer);
    // y or yes, and nothing else: "yesterday" is not one
    return g_ascii_strcasecmp (answer, "y") == 0 || g_ascii_strcasecmp (answer, "yes") == 0;
}

/* --------------------------------------------------------------------------------------------- */

/* A message sent at once: with --yes, or when the user at the terminal says y; else it is kept as
   a draft, and is not lost */
static int
ctl_send (const ctl_target_t *target, char **paths, const char *given, gboolean yes)
{
    g_autoptr (GPtrArray) files = ctl_read_files (paths);
    g_autofree char *text = NULL;
    g_autoptr (GPtrArray) ids = NULL;
    g_autoptr (JsonBuilder) builder = json_builder_new ();
    g_autoptr (JsonGenerator) generator = json_generator_new ();
    g_autoptr (JsonNode) root = NULL;
    g_autofree char *body = NULL;
    g_autoptr (JsonParser) sent = NULL;
    const char *id;

    if (files == NULL)
        return 1;
    text = ctl_text (given);
    if (text == NULL)
        return 1;
    if (*text == '\0' && files->len == 0)
        return ctl_fail ("there is nothing to send: give --text, --file or write the text to stdin");
    // A command of the server is not a message: it would be posted as text.
    if (*text == '/')
        return ctl_fail ("a command cannot be sent; put a space before a text that begins with /");
    if (!yes && !ctl_confirm (target, text, paths))
    {
        // A reply prepared before is not put out of its place by one not sent.
        if (!ctl_put_draft (target, text, files, FALSE))
            return 1;
        return ctl_fail ("Not sent: no --yes; kept as a draft for the %s, in the composer of turbomost",
                         target->root_id != NULL ? "thread" : "channel");
    }
    ids = ctl_upload (target, files);
    if (ids == NULL)
        return 1;
    json_builder_begin_object (builder);
    json_builder_set_member_name (builder, "channel_id");
    json_builder_add_string_value (builder, target->channel_id);
    json_builder_set_member_name (builder, "root_id");
    json_builder_add_string_value (builder, target->root_id != NULL ? target->root_id : "");
    json_builder_set_member_name (builder, "message");
    json_builder_add_string_value (builder, text);
    if (ids->len != 0)
    {
        json_builder_set_member_name (builder, "file_ids");
        json_builder_begin_array (builder);
        for (guint i = 0; i < ids->len; i++)
            json_builder_add_string_value (builder, g_ptr_array_index (ids, i));
        json_builder_end_array (builder);
    }
    json_builder_end_object (builder);
    root = json_builder_get_root (builder);
    json_generator_set_root (generator, root);
    body = json_generator_to_data (generator, NULL);
    sent = ctl_call (target, "POST", "/posts", body);
    id = ctl_object (sent) != NULL ? mm_json_string (ctl_object (sent), "id") : NULL;
    if (id == NULL)
        return 1;
    {
        g_autofree char *base = ctl_link_base (target->host);

        printf ("Sent: %s/_redirect/pl/%s\n", base, id);
    }
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

/* Another text of a message of the user's own, by its link; its files stay */
static int
ctl_edit (const ctl_target_t *target, const char *given)
{
    g_autofree char *text = NULL;
    g_autofree char *me = NULL;
    g_autofree char *part = NULL;
    g_autofree char *path = NULL;
    g_autofree char *body = NULL;
    g_autoptr (JsonParser) post = NULL;
    g_autoptr (JsonParser) done = NULL;

    if (target->post_id == NULL)
        return ctl_fail ("edit takes a link to a message: https://host/team/pl/ID, as read prints");
    part = g_uri_escape_string (target->post_id, NULL, FALSE);
    path = g_strdup_printf ("/posts/%s", part);
    post = ctl_call (target, "GET", path, NULL);
    me = ctl_object (post) != NULL ? ctl_me (target) : NULL;
    if (me == NULL)
        return 1;
    if (g_strcmp0 (mm_json_string (ctl_object (post), "user_id"), me) != 0)
        return ctl_fail ("the message is not yours: only your own can be edited");
    text = ctl_text (given);
    if (text == NULL)
        return 1;
    if (*text == '\0')
        return ctl_fail ("there is no text: give --text or write it to stdin");
    body = mm_json_edit_body (text);
    g_free (path);
    path = g_strdup_printf ("/posts/%s/patch", part);
    done = ctl_call (target, "PUT", path, body);
    if (ctl_object (done) == NULL)
        return 1;
    {
        g_autofree char *base = ctl_link_base (target->host);

        printf ("Changed: %s/_redirect/pl/%s\n", base, target->post_id);
    }
    return 0;
}


/* --------------------------------------------------------------------------------------------- */

/* The words that mention the user, as the server notifies of them: @name, the mention keys of the
   settings, the first name if it is one, and @group of each group of the user */
static GPtrArray *
ctl_mention_words (const ctl_target_t *target, JsonObject *me, char **first, gboolean *failed)
{
    GPtrArray *words = g_ptr_array_new_with_free_func (g_free);
    const char *id = mm_json_string (me, "id");
    const char *name = mm_json_string (me, "username");
    JsonNode *node = json_object_get_member (me, "notify_props");
    JsonObject *props = node != NULL && JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
    const char *keys = props != NULL ? mm_json_string (props, "mention_keys") : NULL;

    if (name != NULL)
        g_ptr_array_add (words, g_strconcat ("@", name, (char *) NULL));
    if (keys != NULL)
    {
        g_auto (GStrv) each = g_strsplit (keys, ",", -1);

        for (char **key = each; *key != NULL; key++)
            if (*g_strstrip (*key) != '\0' && !g_ptr_array_find_with_equal_func (words, *key, g_str_equal, NULL))
                g_ptr_array_add (words, g_strdup (*key));
    }
    *first = NULL;
    *failed = FALSE;
    // The first name, which the server finds as it is written; a key of the same word, found in any
    // case, finds it already.
    if (props != NULL && g_strcmp0 (mm_json_string (props, "first_name"), "true") == 0
        && mm_json_string (me, "first_name") != NULL && *mm_json_string (me, "first_name") != '\0')
    {
        g_autofree char *folded = g_utf8_casefold (mm_json_string (me, "first_name"), -1);
        gboolean keyed = FALSE;

        for (guint i = 0; i < words->len && !keyed; i++)
        {
            g_autofree char *key = g_utf8_casefold (g_ptr_array_index (words, i), -1);

            keyed = strcmp (key, folded) == 0;
        }
        if (!keyed)
        {
            *first = g_strdup (mm_json_string (me, "first_name"));
            g_ptr_array_add (words, g_strdup (*first));
        }
    }
    // Groups need a license: a server with none answers so, and that is not a failure; another
    // failure is, the mentions of the groups not being there.
    if (id != NULL)
    {
        g_autofree char *part = g_uri_escape_string (id, NULL, FALSE);
        g_autofree char *path = g_strdup_printf ("/users/%s/groups", part);
        http_response_t *response = headless_request (
            ctl_headless, mm_api_request_new (target->host, target->token, "GET", path, NULL, NULL));
        const gboolean done = response != NULL && response->state == HTTP_STATE_COMPLETE;
        const int status = done ? response->status : 0;
        g_autoptr (JsonParser) groups = done && status == 200 ? mm_json_response (response, NULL) : NULL;
        JsonArray *array = ctl_array (groups);

        if (!(status == 200 && array != NULL) && status != 403 && status != 404 && status != 501)
        {
            (void) ctl_fail ("GET %s: the groups could not be had; their mentions are not looked for", path);
            *failed = TRUE;
        }
        g_clear_pointer (&response, http_response_free);

        for (guint i = 0; array != NULL && i < json_array_get_length (array); i++)
        {
            JsonObject *each = json_array_get_object_element (array, i);
            const char *group = mm_json_string (each, "name");
            JsonNode *allowed = json_object_get_member (each, "allow_reference");

            // One that may not be mentioned is not looked for.
            if (group != NULL && *group != '\0' && allowed != NULL && JSON_NODE_HOLDS_VALUE (allowed)
                && json_node_get_value_type (allowed) == G_TYPE_BOOLEAN && json_node_get_boolean (allowed))
                g_ptr_array_add (words, g_strconcat ("@", group, (char *) NULL));
        }
    }
    return words;
}


/* --------------------------------------------------------------------------------------------- */

/* Whether the user wrote in the thread of @post after it; -1 if the thread could not be read */
static int
ctl_answered (const ctl_target_t *target, GHashTable *threads, const post_t *post, const char *me)
{
    const char *root = post->root_id != NULL ? post->root_id : post->id;
    GPtrArray *thread = g_hash_table_lookup (threads, root);

    if (!g_hash_table_contains (threads, root))
    {
        g_autofree char *part = g_uri_escape_string (root, NULL, FALSE);
        g_autofree char *path = g_strdup_printf ("/posts/%s/thread", part);
        g_autoptr (JsonParser) answer = ctl_call (target, "GET", path, NULL);

        thread = answer != NULL ? mm_json_posts (json_parser_get_root (answer), NULL) : NULL;
        g_hash_table_insert (threads, g_strdup (root), thread);
    }
    if (thread == NULL)
        return -1;
    for (guint i = 0; i < thread->len; i++)
    {
        const post_t *each = g_ptr_array_index (thread, i);

        // The user, not a webhook of the user
        if (g_strcmp0 (each->user_id, me) == 0 && !each->webhook && each->time_ms > post->time_ms)
            return 1;
    }
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

/* What mentions needs of one server */
typedef struct
{
    ctl_target_t target;
    char *base;
    char *me;
    GHashTable *names;    // of the channels
    GHashTable *threads;  // root -> GPtrArray of its posts, NULL for one not read
    GHashTable *people;
    JsonParser *user;     // /users/me
    JsonParser *teams;    // /users/me/teams
} ctl_server_t;

typedef struct
{
    post_t *post;
    ctl_server_t *server;
} ctl_found_t;

static void
ctl_thread_free (gpointer thread)
{
    if (thread != NULL)
        g_ptr_array_unref (thread);
}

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

static void
ctl_found_free (gpointer data)
{
    ctl_found_t *found = data;

    post_free (found->post);
    g_free (found);
}

static gint
ctl_found_newest (gconstpointer a, gconstpointer b)
{
    const ctl_found_t *x = *(const ctl_found_t *const *) a;
    const ctl_found_t *y = *(const ctl_found_t *const *) b;

    return x->post->time_ms < y->post->time_ms ? 1 : x->post->time_ms > y->post->time_ms ? -1 : 0;
}

/* --------------------------------------------------------------------------------------------- */

/* The messages of a team the search of the server finds for @query since @since_ms, a page at a
   time, added to @found once each. For mentions, @word: of others, and that do mention the user by
   it, as the search finds words, not mentions; NULL for all. */
static int
ctl_search_team (ctl_server_t *server, const char *team, const char *query, const char *word, gboolean exact,
                 gint64 since_ms, int limit, GHashTable *seen, GPtrArray *found)
{
    int taken = 0;  // by this search: past the limit the older ones cannot be among the newest

    g_autofree char *part = g_uri_escape_string (team, NULL, FALSE);
    g_autofree char *path = g_strdup_printf ("/teams/%s/posts/search", part);
    const int per_page = 100;

    g_autofree char *last_first = NULL;  // the first of the page before

    // The newest first: a page with none that new enough ends it, or one not full. A server that
    // gives one page again does not keep it going.
    for (int page = 0;; page++)
    {
        g_autoptr (JsonBuilder) body = json_builder_new ();
        g_autoptr (JsonGenerator) generator = json_generator_new ();
        g_autoptr (JsonNode) root = NULL;
        g_autofree char *text = NULL;
        g_autoptr (JsonParser) answer = NULL;
        g_autoptr (GPtrArray) posts = NULL;
        guint count, recent = 0;

        json_builder_begin_object (body);
        json_builder_set_member_name (body, "terms");
        json_builder_add_string_value (body, query);
        json_builder_set_member_name (body, "is_or_search");
        json_builder_add_boolean_value (body, FALSE);
        // before: and after: are days here, as in the web client, not in UTC
        {
            g_autoptr (GDateTime) now = g_date_time_new_now_local ();

            json_builder_set_member_name (body, "time_zone_offset");
            json_builder_add_int_value (body, g_date_time_get_utc_offset (now) / G_USEC_PER_SEC);
        }
        json_builder_set_member_name (body, "include_deleted_channels");
        json_builder_add_boolean_value (body, FALSE);
        json_builder_set_member_name (body, "page");
        json_builder_add_int_value (body, page);
        json_builder_set_member_name (body, "per_page");
        json_builder_add_int_value (body, per_page);
        json_builder_end_object (body);
        root = json_builder_get_root (body);
        json_generator_set_root (generator, root);
        text = json_generator_to_data (generator, NULL);
        answer = ctl_call (&server->target, "POST", path, text);
        posts = answer != NULL ? mm_json_posts (json_parser_get_root (answer), NULL) : NULL;
        if (posts == NULL)
            return 1;
        count = posts->len;
        if (count != 0)
        {
            const char *head = ((const post_t *) g_ptr_array_index (posts, 0))->id;

            if (g_strcmp0 (head, last_first) == 0 || page >= 1000)
                return ctl_fail ("%s: the pages of the search do not end", path);
            g_free (last_first);
            last_first = g_strdup (head);
        }
        while (posts->len != 0)
        {
            post_t *post = g_ptr_array_steal_index (posts, posts->len - 1);
            g_autofree char *whole = post_whole_text (post);

            recent += post->time_ms >= since_ms;
            // A webhook of the user posts as the user: what it says is not the user's own.
            if (post->id != NULL && post->channel_id != NULL && post->time_ms >= since_ms
                && !g_hash_table_contains (seen, post->id)
                && (word == NULL || ((g_strcmp0 (post->user_id, server->me) != 0 || post->webhook)
                                     && ctl_text_mentions (whole, word, exact))))
            {
                ctl_found_t *each = g_new0 (ctl_found_t, 1);

                g_hash_table_add (seen, g_strdup (post->id));
                each->post = post;
                each->server = server;
                g_ptr_array_add (found, each);
                taken++;
            }
            else
                post_free (post);
        }
        if (count < (guint) per_page || recent == 0 || taken >= limit)
            break;
    }
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

/* The servers asked for, each with the user and the teams: NULL with the reason told for a server
   not signed in to; @failed counts those that did not answer */
static GPtrArray *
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

/* The messages found, the newest @limit of all servers: time, channel, author, the links, and with
   @answered whether the user wrote in the thread after each; @failed counts what could not be had */
static void
ctl_print_found (GPtrArray *servers, GPtrArray *found, int limit, gboolean answered_too, gboolean json,
                 int *failed)
{
    g_autoptr (JsonBuilder) builder = json ? json_builder_new () : NULL;

    g_ptr_array_sort (found, ctl_found_newest);
    if (found->len > (guint) limit)
        g_ptr_array_set_size (found, (guint) limit);
    for (guint k = 0; k < servers->len; k++)
    {
        ctl_server_t *each = g_ptr_array_index (servers, k);
        g_autoptr (GPtrArray) posts = g_ptr_array_new ();

        for (guint i = 0; i < found->len; i++)
            if (((ctl_found_t *) g_ptr_array_index (found, i))->server == each)
                g_ptr_array_add (posts, ((ctl_found_t *) g_ptr_array_index (found, i))->post);
        each->people = ctl_people (&each->target, posts);
    }
    if (builder != NULL)
        json_builder_begin_array (builder);
    for (guint i = 0; i < found->len; i++)
    {
        const ctl_found_t *one = g_ptr_array_index (found, i);
        const post_t *post = one->post;
        ctl_server_t *each = one->server;
        g_autofree char *whole = post_whole_text (post);
        g_autofree char *when = ctl_time (post->time_ms);
        g_autofree char *link = g_strdup_printf ("%s/_redirect/pl/%s", each->base, post->id);
        g_autofree char *thread = g_strdup_printf ("%s/_redirect/pl/%s", each->base,
                                                   post->root_id != NULL ? post->root_id : post->id);
        const char *author = post->named ? post->author : g_hash_table_lookup (each->people, post->user_id);
        const char *channel = ctl_channel_name (&each->target, each->names, post->channel_id);
        const int answered = answered_too ? ctl_answered (&each->target, each->threads, post, each->me) : -2;

        *failed += answered == -1;
        if (builder != NULL)
        {
            json_builder_begin_object (builder);
            json_builder_set_member_name (builder, "server");
            json_builder_add_string_value (builder, each->base);
            json_builder_set_member_name (builder, "id");
            json_builder_add_string_value (builder, post->id);
            json_builder_set_member_name (builder, "link");
            json_builder_add_string_value (builder, link);
            json_builder_set_member_name (builder, "thread");
            json_builder_add_string_value (builder, thread);
            json_builder_set_member_name (builder, "channel");
            json_builder_add_string_value (builder, channel);
            json_builder_set_member_name (builder, "channel_id");
            json_builder_add_string_value (builder, post->channel_id);
            json_builder_set_member_name (builder, "author");
            json_builder_add_string_value (builder, author);
            json_builder_set_member_name (builder, "time");
            json_builder_add_int_value (builder, post->time_ms);
            if (answered >= 0)
            {
                json_builder_set_member_name (builder, "answered");
                json_builder_add_boolean_value (builder, answered == 1);
            }
            json_builder_set_member_name (builder, "text");
            json_builder_add_string_value (builder, whole);
            json_builder_end_object (builder);
        }
        else
        {
            g_autofree char *line = g_utf8_substring (whole, 0, MIN (300, g_utf8_strlen (whole, -1)));

            g_strdelimit (line, "\n\t", ' ');
            // A reply leads to its thread too, as read prints it
            ctl_print ("%s  %s  %s  %s%s%s%s%s%s%s\n  %s\n", when, channel, author != NULL ? author : "?", link,
                       post->root_id != NULL ? " (reply in the thread " : "", post->root_id != NULL ? thread : "",
                       post->root_id != NULL ? ")" : "", answered_too ? "  [" : "",
                       answered == 1 ? "answered" : answered == 0 ? "not answered" : answered == -1 ? "?" : "",
                       answered_too ? "]" : "", line);
        }
    }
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
}

/* --------------------------------------------------------------------------------------------- */

/* The day before @since_ms, as the search takes after:, by days; the time is looked at here */
static char *
ctl_search_after (gint64 since_ms)
{
    g_autoptr (GDateTime) day = g_date_time_new_from_unix_local (since_ms / 1000 - 86400);

    return g_date_time_format (day, "%Y-%m-%d");
}

/* --------------------------------------------------------------------------------------------- */

/* The messages that mention the user since @since_ms, newest first, of all servers or of @server:
   who, where, the link, and whether the user wrote in that thread after it */
static int
ctl_mentions (const char *server, gint64 since_ms, int limit, gboolean json)
{
    int failed = 0;
    g_autoptr (GPtrArray) servers = ctl_servers_open (server, &failed);
    g_autoptr (GPtrArray) found = g_ptr_array_new_with_free_func (ctl_found_free);
    g_autofree char *after = ctl_search_after (since_ms);

    if (servers == NULL)
        return 1;
    for (guint k = 0; k < servers->len; k++)
    {
        ctl_server_t *each = g_ptr_array_index (servers, k);
        JsonArray *array = ctl_array (each->teams);
        g_autoptr (GPtrArray) words = NULL;
        g_autoptr (GHashTable) seen = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
        g_autofree char *first = NULL;
        gboolean groups_failed;

        words = ctl_mention_words (&each->target, ctl_object (each->user), &first, &groups_failed);
        failed += groups_failed;
        // In each team, a word at a time: the search of the server finds none for several words
        // with "or". The direct messages, which have no team, come with each, and are taken once.
        for (guint i = 0; i < json_array_get_length (array); i++)
        {
            const char *team = mm_json_string (json_array_get_object_element (array, i), "id");

            for (guint w = 0; team != NULL && w < words->len; w++)
            {
                const char *word = g_ptr_array_index (words, w);
                // In quotes: a word of the settings is words, not a filter, as from:anna would be
                g_autofree char *bare = g_strdelimit (g_strdup (word), "\"", ' ');
                g_autofree char *query = g_strdup_printf ("\"%s\" after:%s", bare, after);

                failed += ctl_search_team (each, team, query, word, g_strcmp0 (word, first) == 0, since_ms, limit,
                                           seen, found);
            }
        }
    }
    ctl_print_found (servers, found, limit, TRUE, json, &failed);
    return failed != 0 ? 1 : 0;
}

/* --------------------------------------------------------------------------------------------- */

/* The messages the search of the server finds for @terms, as in the web client: words, "a phrase",
   from:, in:, before:, after:; since @since_ms, or of any time for -1; newest first */
static int
ctl_search (const char *terms, const char *server, gint64 since_ms, int limit, gboolean json)
{
    int failed = 0;
    g_autoptr (GPtrArray) servers = ctl_servers_open (server, &failed);
    g_autoptr (GPtrArray) found = g_ptr_array_new_with_free_func (ctl_found_free);
    g_autofree char *folded = g_utf8_casefold (terms, -1);
    // An after: of the terms is kept: the server takes the last one. --since is looked at here anyway.
    const gboolean own_after = g_str_has_prefix (folded, "after:") || strstr (folded, " after:") != NULL;
    g_autofree char *after = since_ms >= 0 && !own_after ? ctl_search_after (since_ms) : NULL;
    g_autofree char *query = after != NULL ? g_strdup_printf ("%s after:%s", terms, after) : g_strdup (terms);

    if (servers == NULL)
        return 1;
    for (guint k = 0; k < servers->len; k++)
    {
        ctl_server_t *each = g_ptr_array_index (servers, k);
        JsonArray *array = ctl_array (each->teams);
        g_autoptr (GHashTable) seen = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);

        // The direct messages, which have no team, come with each team, and are taken once.
        for (guint i = 0; i < json_array_get_length (array); i++)
        {
            const char *team = mm_json_string (json_array_get_object_element (array, i), "id");

            if (team != NULL)
                failed += ctl_search_team (each, team, query, NULL, FALSE, MAX (since_ms, 0), limit, seen, found);
        }
    }
    ctl_print_found (servers, found, limit, FALSE, json, &failed);
    return failed != 0 ? 1 : 0;
}

/* --------------------------------------------------------------------------------------------- */

/* A request of what a server may not have, as threads with no collapsed threads: its JSON, NULL for
   none; @failed set when it is a failure and not that */
static JsonParser *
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

typedef struct
{
    char *server;
    char *name;
    char *channel_id;
    char *link;
    gint64 unread, mentions, last_ms;
    gint64 replies;  // of a thread
    gboolean muted;
    char *text;  // of the first message of a thread, NULL for a channel
    char *author_id;  // of the first message of a thread
    char *author;
} ctl_unread_t;

static void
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

static gint
ctl_unread_newest (gconstpointer a, gconstpointer b)
{
    const ctl_unread_t *x = *(const ctl_unread_t *const *) a;
    const ctl_unread_t *y = *(const ctl_unread_t *const *) b;

    return x->last_ms < y->last_ms ? 1 : x->last_ms > y->last_ms ? -1 : 0;
}

static gint
ctl_unread_order (gconstpointer a, gconstpointer b)
{
    const ctl_unread_t *x = *(const ctl_unread_t *const *) a;
    const ctl_unread_t *y = *(const ctl_unread_t *const *) b;

    // Mentions first, then the newest
    if ((x->mentions != 0) != (y->mentions != 0))
        return x->mentions != 0 ? -1 : 1;
    return x->last_ms < y->last_ms ? 1 : x->last_ms > y->last_ms ? -1 : 0;
}

/* --------------------------------------------------------------------------------------------- */

/* The names of the conversations with a person among @channels (JsonObject), @person each, asked
   for in one request, put in @names by the channel; the others by ctl_channel_title () */
static void
ctl_name_channels (const ctl_server_t *server, GPtrArray *channels, GHashTable *names)
{
    g_autoptr (GPtrArray) ids = g_ptr_array_new_with_free_func (g_free);
    g_autoptr (GHashTable) peer_of = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
    g_autoptr (JsonParser) users = NULL;
    JsonArray *array;

    for (guint i = 0; i < channels->len; i++)
    {
        JsonObject *channel = g_ptr_array_index (channels, i);
        const char *id = mm_json_string (channel, "id");
        const char *name = mm_json_string (channel, "name");
        const char *display = mm_json_string (channel, "display_name");

        if (id == NULL || g_hash_table_contains (names, id))
            continue;
        if (g_strcmp0 (mm_json_string (channel, "type"), "D") == 0 && (display == NULL || *display == '\0')
            && name != NULL && strstr (name, "__") != NULL)
        {
            g_auto (GStrv) pair = g_strsplit (name, "__", 2);
            const char *other = g_strcmp0 (pair[0], server->me) == 0 ? pair[1] : pair[0];

            g_hash_table_replace (peer_of, g_strdup (id), g_strdup (other));
            g_ptr_array_add (ids, g_strdup (other));
        }
        else
            g_hash_table_insert (names, g_strdup (id), ctl_channel_title (&server->target, channel));
    }
    if (ids->len == 0)
        return;
    {
        g_autofree char *body = mm_json_ids_body (ids);

        users = ctl_call (&server->target, "POST", "/users/ids", body);
    }
    array = ctl_array (users);
    for (guint i = 0; array != NULL && i < json_array_get_length (array); i++)
    {
        JsonObject *user = json_array_get_object_element (array, i);
        const char *user_id = mm_json_string (user, "id");
        const char *username = mm_json_string (user, "username");
        GHashTableIter iter;
        gpointer channel, peer;

        g_hash_table_iter_init (&iter, peer_of);
        while (user_id != NULL && username != NULL && g_hash_table_iter_next (&iter, &channel, &peer))
            if (strcmp (peer, user_id) == 0)
                g_hash_table_replace (names, g_strdup (channel), g_strdup_printf ("@%s", username));
    }
}

/* --------------------------------------------------------------------------------------------- */

/* Whether the user has the replies of threads collapsed, which the channels then count apart: the
   setting of the server, and the user's own where the server lets it be chosen */
static gboolean
ctl_collapsed (const ctl_target_t *target, int *failed)
{
    g_autoptr (JsonParser) config = ctl_call (target, "GET", "/config/client?format=old", NULL);
    const char *setting = ctl_object (config) != NULL ? mm_json_string (ctl_object (config), "CollapsedThreads") : NULL;
    g_autoptr (JsonParser) preferences = NULL;
    JsonArray *array;

    // Not known is told: the counts may be of the other kind.
    if (ctl_object (config) == NULL)
        (*failed)++;
    if (setting == NULL || *setting == '\0' || strcmp (setting, "disabled") == 0)
        return FALSE;
    if (strcmp (setting, "always_on") == 0)
        return TRUE;
    preferences = ctl_call (target, "GET", "/users/me/preferences/display_settings", NULL);
    array = ctl_array (preferences);
    if (array == NULL)
        (*failed)++;
    for (guint i = 0; array != NULL && i < json_array_get_length (array); i++)
    {
        JsonObject *each = json_array_get_object_element (array, i);

        if (g_strcmp0 (mm_json_string (each, "name"), "collapsed_reply_threads") == 0)
            return g_strcmp0 (mm_json_string (each, "value"), "on") == 0;
    }
    return strcmp (setting, "default_on") == 0;
}

/* --------------------------------------------------------------------------------------------- */

/* The threads the user follows in a team (@part, in the address), with @unread_only those with
   replies or mentions not read, a page at a time, the next before the last of the one before, as
   many as @limit or a few more; added to @out (ctl_unread_t) once each by @seen. A server with no
   threads has none. The count of what could not be had. */
static int
ctl_team_threads (ctl_server_t *server, const char *part, gboolean unread_only, int limit, GHashTable *seen,
                  GPtrArray *out)
{
    g_autofree char *before = NULL;
    g_autofree char *path = NULL;
    g_autoptr (JsonParser) unread_threads = NULL;
    JsonArray *array;
    gboolean optional_failed;
    int failed = 0;
    guint taken = 0;

    for (int page = 0; page < 200; page++)
    {
        g_autofree char *where = before != NULL ? g_uri_escape_string (before, NULL, FALSE) : NULL;
        guint count;

        g_free (path);
        path = g_strdup_printf ("/users/me/teams/%s/threads?%sextended=true&deleted=false"
                                "&per_page=50%s%s", part, unread_only ? "unread=true&" : "", where != NULL ? "&before=" : "",
                                where != NULL ? where : "");
        g_clear_object (&unread_threads);
        unread_threads = ctl_call_optional (&server->target, path, &optional_failed);
        failed += optional_failed;
        // Only the first page may tell that the server has no threads; a later one not.
        if (unread_threads == NULL && !optional_failed && page != 0)
        {
            failed += ctl_fail ("GET %s: the next page of the threads did not come; not all are here", path);
            break;
        }
        array = ctl_object (unread_threads) != NULL ? mm_json_array (ctl_object (unread_threads), "threads")
                                                    : NULL;
        // An answer with no list of threads, which may be null for none, is not an empty one.
        if (unread_threads != NULL && array == NULL)
        {
            JsonNode *member = ctl_object (unread_threads) != NULL
                ? json_object_get_member (ctl_object (unread_threads), "threads") : NULL;

            if (member == NULL || !JSON_NODE_HOLDS_NULL (member))
            {
                failed += ctl_fail ("GET %s: there is no list of threads in the answer", path);
                break;
            }
        }
        count = array != NULL ? json_array_get_length (array) : 0;
        for (guint j = 0; j < count; j++)
        {
            JsonObject *thread = json_array_get_object_element (array, j);
            const char *id = thread != NULL ? mm_json_string (thread, "id") : NULL;
            JsonNode *node = id != NULL ? json_object_get_member (thread, "post") : NULL;
            JsonObject *post = node != NULL && JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node)
                                                                              : NULL;
            const char *channel = post != NULL ? mm_json_string (post, "channel_id") : NULL;
            const char *message = post != NULL ? mm_json_string (post, "message") : NULL;
            g_autofree char *key = id != NULL ? g_strconcat ("thread:", id, (char *) NULL) : NULL;
            ctl_unread_t *u;

            // Read when both are none, as turbomost counts them
            if (channel == NULL
                || (unread_only && mm_json_integer (thread, "unread_replies") <= 0
                    && mm_json_integer (thread, "unread_mentions") <= 0)
                || g_hash_table_contains (seen, key))
                continue;
            g_hash_table_add (seen, g_steal_pointer (&key));
            u = g_new0 (ctl_unread_t, 1);
            u->server = g_strdup (server->base);
            u->channel_id = g_strdup (channel);
            u->link = g_strdup_printf ("%s/_redirect/pl/%s", server->base, id);
            u->unread = MAX (0, mm_json_integer (thread, "unread_replies"));
            u->mentions = MAX (0, mm_json_integer (thread, "unread_mentions"));
            // A thread with no reply is as new as its first message, as turbomost has it
            u->last_ms = MAX (mm_json_integer (thread, "last_reply_at"), mm_json_integer (post, "create_at"));
            u->text = g_strdup (message != NULL ? message : "");
            u->replies = MAX (0, mm_json_integer (thread, "reply_count"));
            u->author_id = g_strdup (mm_json_string (post, "user_id"));
            g_ptr_array_add (out, u);
            taken++;
        }
        // A page not full is the last; one that gives the same again ends it too.
        if (count < 50 || taken >= (guint) limit)
            break;
        {
            const char *last = mm_json_string (json_array_get_object_element (array, count - 1), "id");

            if (last == NULL || g_strcmp0 (last, before) == 0 || page == 199)
            {
                failed += ctl_fail ("GET %s: the pages of the threads do not end; not all are here", path);
                break;
            }
            g_free (before);
            before = g_strdup (last);
        }
    }
    return failed;
}

/* --------------------------------------------------------------------------------------------- */

/* The channels and the threads with messages not read, of all servers or of @server, as turbomost
   counts them; nothing is marked as read */
static int
ctl_unread (const char *server, gboolean json)
{
    int failed = 0;
    g_autoptr (GPtrArray) servers = ctl_servers_open (server, &failed);
    g_autoptr (GPtrArray) channels = g_ptr_array_new_with_free_func (ctl_unread_free);
    g_autoptr (GPtrArray) threads = g_ptr_array_new_with_free_func (ctl_unread_free);

    if (servers == NULL)
        return 1;
    for (guint k = 0; k < servers->len; k++)
    {
        ctl_server_t *each = g_ptr_array_index (servers, k);
        JsonArray *teams = ctl_array (each->teams);
        g_autoptr (GHashTable) seen = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
        // With the replies collapsed the channels count their first messages, the threads the replies.
        const gboolean collapsed = ctl_collapsed (&each->target, &failed);
        // The channels as they came, for their names: no request more for each
        g_autoptr (GHashTable) known =
            g_hash_table_new_full (g_str_hash, g_str_equal, g_free, (GDestroyNotify) json_object_unref);

        for (guint i = 0; i < json_array_get_length (teams); i++)
        {
            JsonObject *team = json_array_get_object_element (teams, i);
            const char *team_id = mm_json_string (team, "id");
            const char *team_name = mm_json_string (team, "name");
            g_autofree char *part = team_id != NULL ? g_uri_escape_string (team_id, NULL, FALSE) : NULL;
            g_autofree char *path = NULL;
            g_autoptr (JsonParser) list = NULL;
            g_autoptr (JsonParser) members = NULL;
            g_autoptr (GHashTable) member_of = g_hash_table_new (g_str_hash, g_str_equal);
            JsonArray *array;

            if (team_id == NULL || team_name == NULL)
                continue;
            path = g_strdup_printf ("/users/me/teams/%s/channels/members", part);
            members = ctl_call (&each->target, "GET", path, NULL);
            g_free (path);
            path = g_strdup_printf ("/users/me/teams/%s/channels", part);
            list = members != NULL ? ctl_call (&each->target, "GET", path, NULL) : NULL;
            if (ctl_array (members) == NULL || ctl_array (list) == NULL)
            {
                failed++;
                continue;
            }
            array = ctl_array (members);
            for (guint j = 0; j < json_array_get_length (array); j++)
            {
                JsonObject *member = json_array_get_object_element (array, j);
                const char *id = member != NULL ? mm_json_string (member, "channel_id") : NULL;

                if (id != NULL)
                    g_hash_table_insert (member_of, (gpointer) id, member);
            }
            // The direct messages come with each team: once
            array = ctl_array (list);
            for (guint j = 0; j < json_array_get_length (array); j++)
            {
                JsonObject *channel = json_array_get_object_element (array, j);
                const char *id = channel != NULL ? mm_json_string (channel, "id") : NULL;
                const char *name = channel != NULL ? mm_json_string (channel, "name") : NULL;
                JsonObject *member = id != NULL ? g_hash_table_lookup (member_of, id) : NULL;
                JsonNode *props = member != NULL ? json_object_get_member (member, "notify_props") : NULL;
                gint64 unread, mentions;
                ctl_unread_t *u;

                if (id != NULL && !g_hash_table_contains (known, id))
                    g_hash_table_insert (known, g_strdup (id), json_object_ref (channel));
                if (member == NULL || name == NULL || g_hash_table_contains (seen, id)
                    || mm_json_integer (channel, "delete_at") != 0)
                    continue;
                g_hash_table_add (seen, g_strdup (id));
                if (collapsed && json_object_has_member (channel, "total_msg_count_root")
                    && json_object_has_member (member, "msg_count_root"))
                {
                    unread = MAX (0, mm_json_integer (channel, "total_msg_count_root")
                                         - MAX (0, mm_json_integer (member, "msg_count_root")));
                    mentions = MAX (0, mm_json_integer (member, "mention_count_root"));
                }
                else
                {
                    unread = MAX (0, mm_json_integer (channel, "total_msg_count")
                                         - MAX (0, mm_json_integer (member, "msg_count")));
                    mentions = MAX (0, mm_json_integer (member, "mention_count"));
                }
                if (unread == 0 && mentions == 0)
                    continue;
                u = g_new0 (ctl_unread_t, 1);
                u->server = g_strdup (each->base);
                u->channel_id = g_strdup (id);
                // As Copy link gives it: read, draft and send take it.
                u->link = g_strdup_printf ("%s/%s/channels/%s", each->base, team_name, name);
                u->unread = unread;
                u->mentions = mentions;
                u->last_ms = mm_json_integer (channel, "last_post_at");
                u->muted = props != NULL && JSON_NODE_HOLDS_OBJECT (props)
                    && g_strcmp0 (mm_json_string (json_node_get_object (props), "mark_unread"), "mention") == 0;
                g_ptr_array_add (channels, u);
            }
            // The threads followed with replies or mentions not read; a server with none has none.
            failed += ctl_team_threads (each, part, TRUE, G_MAXINT, seen, threads);
        }
        // Their names, the conversations with people in one request
        {
            g_autoptr (GPtrArray) wanted = g_ptr_array_new ();

            for (int part = 0; part < 2; part++)
            {
                GPtrArray *list = part == 0 ? channels : threads;

                for (guint i = 0; i < list->len; i++)
                {
                    ctl_unread_t *u = g_ptr_array_index (list, i);
                    JsonObject *channel = g_hash_table_lookup (known, u->channel_id);

                    if (u->name == NULL && strcmp (u->server, each->base) == 0 && channel != NULL)
                        g_ptr_array_add (wanted, channel);
                }
            }
            ctl_name_channels (each, wanted, each->names);
            for (int part = 0; part < 2; part++)
            {
                GPtrArray *list = part == 0 ? channels : threads;

                for (guint i = 0; i < list->len; i++)
                {
                    ctl_unread_t *u = g_ptr_array_index (list, i);

                    if (u->name == NULL && strcmp (u->server, each->base) == 0)
                        u->name = g_strdup (ctl_channel_name (&each->target, each->names, u->channel_id));
                }
            }
        }
    }
    g_ptr_array_sort (channels, ctl_unread_order);
    g_ptr_array_sort (threads, ctl_unread_order);
    if (json)
    {
        g_autoptr (JsonBuilder) builder = json_builder_new ();
        g_autoptr (JsonGenerator) generator = json_generator_new ();
        g_autoptr (JsonNode) root = NULL;
        g_autofree char *out = NULL;

        json_builder_begin_object (builder);
        for (int part = 0; part < 2; part++)
        {
            GPtrArray *list = part == 0 ? channels : threads;

            json_builder_set_member_name (builder, part == 0 ? "channels" : "threads");
            json_builder_begin_array (builder);
            for (guint i = 0; i < list->len; i++)
            {
                const ctl_unread_t *u = g_ptr_array_index (list, i);

                json_builder_begin_object (builder);
                json_builder_set_member_name (builder, "server");
                json_builder_add_string_value (builder, u->server);
                json_builder_set_member_name (builder, "channel");
                json_builder_add_string_value (builder, u->name);
                json_builder_set_member_name (builder, "channel_id");
                json_builder_add_string_value (builder, u->channel_id);
                json_builder_set_member_name (builder, "link");
                json_builder_add_string_value (builder, u->link);
                json_builder_set_member_name (builder, "unread");
                json_builder_add_int_value (builder, u->unread);
                json_builder_set_member_name (builder, "mentions");
                json_builder_add_int_value (builder, u->mentions);
                json_builder_set_member_name (builder, "time");
                json_builder_add_int_value (builder, u->last_ms);
                if (part == 0)
                {
                    json_builder_set_member_name (builder, "muted");
                    json_builder_add_boolean_value (builder, u->muted);
                }
                else
                {
                    json_builder_set_member_name (builder, "text");
                    json_builder_add_string_value (builder, u->text);
                }
                json_builder_end_object (builder);
            }
            json_builder_end_array (builder);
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
        for (guint i = 0; i < channels->len; i++)
        {
            const ctl_unread_t *u = g_ptr_array_index (channels, i);

            g_autofree char *mentions = u->mentions != 0
                ? g_strdup_printf (", %" G_GINT64_FORMAT " mention%s", u->mentions, u->mentions == 1 ? "" : "s")
                : g_strdup ("");

            ctl_print ("%s  %" G_GINT64_FORMAT " new%s%s  %s\n", u->name, u->unread, mentions,
                       u->muted ? ", muted" : "", u->link);
        }
        for (guint i = 0; i < threads->len; i++)
        {
            const ctl_unread_t *u = g_ptr_array_index (threads, i);
            g_autofree char *line = g_utf8_validate (u->text, -1, NULL)
                ? g_utf8_substring (u->text, 0, MIN (80, g_utf8_strlen (u->text, -1))) : g_strdup ("?");

            g_autofree char *mentions = u->mentions != 0
                ? g_strdup_printf (", %" G_GINT64_FORMAT " mention%s", u->mentions, u->mentions == 1 ? "" : "s")
                : g_strdup ("");

            g_strdelimit (line, "\n\t", ' ');
            ctl_print ("thread in %s  %" G_GINT64_FORMAT " new repl%s%s  %s\n  %s\n", u->name, u->unread,
                       u->unread == 1 ? "y" : "ies", mentions, u->link, line);
        }
    }
    return failed != 0 ? 1 : 0;
}

/* --------------------------------------------------------------------------------------------- */

/* The names of people by their IDs, "Full Name (@name)" or "@name", in one request */
static GHashTable *
ctl_user_names (const ctl_target_t *target, GPtrArray *ids, int *failed)
{
    GHashTable *names = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
    g_autofree char *body = NULL;
    g_autoptr (JsonParser) users = NULL;
    JsonArray *array;

    if (ids->len == 0)
        return names;
    body = mm_json_ids_body (ids);
    users = ctl_call (target, "POST", "/users/ids", body);
    array = ctl_array (users);
    // Their IDs stand for them then, and that is told.
    *failed += array == NULL;
    for (guint i = 0; array != NULL && i < json_array_get_length (array); i++)
    {
        JsonObject *user = json_array_get_object_element (array, i);
        const char *id = mm_json_string (user, "id");
        const char *name = mm_json_string (user, "username");
        const char *first = mm_json_string (user, "first_name");
        const char *last = mm_json_string (user, "last_name");
        g_autofree char *full = g_strstrip (g_strdup_printf ("%s %s", first != NULL ? first : "", last != NULL ? last : ""));

        if (id != NULL && name != NULL)
            g_hash_table_replace (names, g_strdup (id),
                                  *full != '\0' ? g_strdup_printf ("%s (@%s)", full, name) : g_strdup_printf ("@%s", name));
    }
    return names;
}

/* --------------------------------------------------------------------------------------------- */

/* The threads the user follows, as the Threads view of turbomost has them, of all servers or of
   @server, the newest reply first; with @unread_only those with replies or mentions not read */
static int
ctl_threads (const char *server, gboolean unread_only, int limit, gboolean json)
{
    int failed = 0;
    g_autoptr (GPtrArray) servers = ctl_servers_open (server, &failed);
    g_autoptr (GPtrArray) threads = g_ptr_array_new_with_free_func (ctl_unread_free);

    if (servers == NULL)
        return 1;
    for (guint k = 0; k < servers->len; k++)
    {
        ctl_server_t *each = g_ptr_array_index (servers, k);
        JsonArray *teams = ctl_array (each->teams);
        g_autoptr (GHashTable) seen = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);

        for (guint i = 0; i < json_array_get_length (teams); i++)
        {
            const char *team = mm_json_string (json_array_get_object_element (teams, i), "id");
            g_autofree char *part = team != NULL ? g_uri_escape_string (team, NULL, FALSE) : NULL;

            if (part != NULL)
                failed += ctl_team_threads (each, part, unread_only, limit, seen, threads);
        }
    }
    // The newest reply first, of all servers, as many as asked for; then the names of those alone
    g_ptr_array_sort (threads, ctl_unread_newest);
    if (threads->len > (guint) limit)
        g_ptr_array_set_size (threads, (guint) limit);
    for (guint k = 0; k < servers->len; k++)
    {
        ctl_server_t *each = g_ptr_array_index (servers, k);
        g_autoptr (GPtrArray) channels = g_ptr_array_new_with_free_func ((GDestroyNotify) g_object_unref);
        g_autoptr (GPtrArray) objects = g_ptr_array_new ();
        g_autoptr (GHashTable) asked = g_hash_table_new (g_str_hash, g_str_equal);
        g_autoptr (GPtrArray) ids = g_ptr_array_new_with_free_func (g_free);
        g_autoptr (GHashTable) people = NULL;

        // The channels, each once, and the conversations with people named in one request
        for (guint i = 0; i < threads->len; i++)
        {
            ctl_unread_t *u = g_ptr_array_index (threads, i);
            g_autofree char *part = NULL;
            g_autofree char *path = NULL;
            JsonParser *channel;

            if (strcmp (u->server, each->base) != 0)
                continue;
            if (g_hash_table_contains (asked, u->channel_id) || g_hash_table_contains (each->names, u->channel_id))
                continue;
            g_hash_table_add (asked, u->channel_id);
            part = g_uri_escape_string (u->channel_id, NULL, FALSE);
            path = g_strdup_printf ("/channels/%s", part);
            channel = ctl_call (&each->target, "GET", path, NULL);
            if (ctl_object (channel) == NULL)
            {
                failed++;
                g_clear_object (&channel);
                continue;
            }
            g_ptr_array_add (channels, channel);
            g_ptr_array_add (objects, ctl_object (channel));
        }
        ctl_name_channels (each, objects, each->names);
        for (guint i = 0; i < threads->len; i++)
        {
            ctl_unread_t *u = g_ptr_array_index (threads, i);

            if (strcmp (u->server, each->base) == 0 && u->author_id != NULL && !g_ptr_array_find_with_equal_func (ids, u->author_id, g_str_equal, NULL))
                g_ptr_array_add (ids, g_strdup (u->author_id));
        }
        people = ctl_user_names (&each->target, ids, &failed);
        for (guint i = 0; i < threads->len; i++)
        {
            ctl_unread_t *u = g_ptr_array_index (threads, i);
            const char *name = g_hash_table_lookup (each->names, u->channel_id);
            const char *author = u->author_id != NULL ? g_hash_table_lookup (people, u->author_id) : NULL;

            if (strcmp (u->server, each->base) != 0)
                continue;
            u->name = g_strdup (name != NULL ? name : u->channel_id);
            u->author = g_strdup (author != NULL ? author : u->author_id != NULL ? u->author_id : "?");
        }
    }
    if (json)
    {
        g_autoptr (JsonBuilder) builder = json_builder_new ();
        g_autoptr (JsonGenerator) generator = json_generator_new ();
        g_autoptr (JsonNode) root = NULL;
        g_autofree char *out = NULL;

        json_builder_begin_array (builder);
        for (guint i = 0; i < threads->len; i++)
        {
            const ctl_unread_t *u = g_ptr_array_index (threads, i);

            json_builder_begin_object (builder);
            json_builder_set_member_name (builder, "server");
            json_builder_add_string_value (builder, u->server);
            json_builder_set_member_name (builder, "channel");
            json_builder_add_string_value (builder, u->name);
            json_builder_set_member_name (builder, "channel_id");
            json_builder_add_string_value (builder, u->channel_id);
            json_builder_set_member_name (builder, "link");
            json_builder_add_string_value (builder, u->link);
            json_builder_set_member_name (builder, "author");
            json_builder_add_string_value (builder, u->author);
            json_builder_set_member_name (builder, "replies");
            json_builder_add_int_value (builder, u->replies);
            json_builder_set_member_name (builder, "unread");
            json_builder_add_int_value (builder, u->unread);
            json_builder_set_member_name (builder, "mentions");
            json_builder_add_int_value (builder, u->mentions);
            json_builder_set_member_name (builder, "time");
            json_builder_add_int_value (builder, u->last_ms);
            json_builder_set_member_name (builder, "text");
            json_builder_add_string_value (builder, u->text);
            json_builder_end_object (builder);
        }
        json_builder_end_array (builder);
        root = json_builder_get_root (builder);
        json_generator_set_root (generator, root);
        json_generator_set_pretty (generator, TRUE);
        out = json_generator_to_data (generator, NULL);
        printf ("%s\n", out);
        return failed != 0 ? 1 : 0;
    }
    for (guint i = 0; i < threads->len; i++)
    {
        const ctl_unread_t *u = g_ptr_array_index (threads, i);
        g_autofree char *when = ctl_time (u->last_ms);
        g_autofree char *line = g_utf8_validate (u->text, -1, NULL)
            ? g_utf8_substring (u->text, 0, MIN (100, g_utf8_strlen (u->text, -1))) : g_strdup ("?");
        g_autofree char *news = u->unread != 0 || u->mentions != 0
            ? g_strdup_printf (", %" G_GINT64_FORMAT " new%s", u->unread,
                               u->mentions != 0 ? ", mentioned" : "")
            : g_strdup ("");

        g_strdelimit (line, "\n\t", ' ');
        ctl_print ("%s  %s  %s: %s\n  %" G_GINT64_FORMAT " repl%s%s  %s\n", when, u->name, u->author, line,
                   u->replies, u->replies == 1 ? "y" : "ies", news, u->link);
    }
    return failed != 0 ? 1 : 0;
}

/* --------------------------------------------------------------------------------------------- */

/* What @target leads to marked as read, as when it is opened in turbomost: the thread of a link to a
   message where the replies are collapsed, else its channel */
static int
ctl_mark_read (const ctl_target_t *target)
{
    int failed = 0;
    const gboolean collapsed = target->root_id != NULL && ctl_collapsed (target, &failed);
    g_autoptr (JsonParser) done = NULL;

    if (failed != 0)
        return 1;
    if (collapsed)
    {
        g_autofree char *channel_part = g_uri_escape_string (target->channel_id, NULL, FALSE);
        g_autofree char *channel_path = g_strdup_printf ("/channels/%s", channel_part);
        g_autoptr (JsonParser) channel = ctl_call (target, "GET", channel_path, NULL);
        const char *team = ctl_object (channel) != NULL ? mm_json_string (ctl_object (channel), "team_id") : NULL;
        g_autoptr (JsonParser) teams = NULL;
        g_autofree char *team_part = NULL;
        g_autofree char *root_part = NULL;
        g_autofree char *path = NULL;

        if (ctl_object (channel) == NULL)
            return 1;
        // A conversation with a person has no team: any of the user's will do.
        if (team == NULL || *team == '\0')
        {
            JsonArray *array;

            teams = ctl_call (target, "GET", "/users/me/teams", NULL);
            array = ctl_array (teams);
            team = array != NULL && json_array_get_length (array) != 0
                ? mm_json_string (json_array_get_object_element (array, 0), "id") : NULL;
            if (team == NULL)
                return ctl_fail ("the user is in no team, which a thread is marked read in");
        }
        team_part = g_uri_escape_string (team, NULL, FALSE);
        root_part = g_uri_escape_string (target->root_id, NULL, FALSE);
        // Read up to its last reply, by the clock of the server, as turbomost marks it
        {
            g_autofree char *thread_path = g_strdup_printf ("/posts/%s/thread", root_part);
            g_autoptr (JsonParser) answer = ctl_call (target, "GET", thread_path, NULL);
            g_autoptr (GPtrArray) posts = answer != NULL ? mm_json_posts (json_parser_get_root (answer), NULL) : NULL;
            gint64 last = 0;

            for (guint i = 0; posts != NULL && i < posts->len; i++)
                last = MAX (last, ((const post_t *) g_ptr_array_index (posts, i))->time_ms);
            if (last == 0)
                return answer != NULL ? ctl_fail ("%s: no messages in the thread", thread_path) : 1;
            path = g_strdup_printf ("/users/me/teams/%s/threads/%s/read/%" G_GINT64_FORMAT, team_part, root_part,
                                    last);
        }
        done = ctl_call (target, "PUT", path, NULL);
        if (done == NULL)
            return 1;
        printf ("The thread is read.\n");
        return 0;
    }
    {
        g_autofree char *body = mm_json_view_body (target->channel_id);

        done = ctl_call (target, "POST", "/channels/members/me/view", body);
    }
    if (done == NULL)
        return 1;
    printf ("The channel is read.\n");
    return 0;
}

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
static int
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
static int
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

/* --------------------------------------------------------------------------------------------- */

/* What watch keeps of a server it listens to */
typedef struct
{
    char *base;
    char *me;
    ws_worker_t *ws;
    gboolean mentions_only;
    gboolean json;
    gboolean signed_in;
    gboolean ever;    // signed in once at least
    gboolean told;    // that it cannot connect, once
    gboolean failed;  // refused, or with no WebSocket
    char *url;
    char *challenge;
    gint64 until_ms;  // nothing after it is told; 0 for no end
} ctl_watch_t;

static volatile sig_atomic_t ctl_watch_stop = 0;
static gboolean ctl_watch_output_failed = FALSE;  // what reads it is gone or full: nothing more to tell

static void
ctl_watch_signal (int sig)
{
    (void) sig;
    ctl_watch_stop = 1;
}

/* --------------------------------------------------------------------------------------------- */

/* A message posted, as the WebSocket tells it: printed if it is of another, and with --mentions if
   it mentions the user or is in a conversation with them */
static void
ctl_watch_posted (ctl_watch_t *watch, JsonObject *data)
{
    g_autoptr (JsonParser) parser = json_parser_new ();
    const char *text = mm_json_string (data, "post");
    const char *mentions = mm_json_string (data, "mentions");
    const char *type = mm_json_string (data, "channel_type");
    const char *channel = mm_json_string (data, "channel_display_name");
    const char *sender = mm_json_string (data, "sender_name");
    JsonNode *root;
    post_t *post;
    gboolean mentioned = FALSE;
    const gboolean direct = g_strcmp0 (type, "D") == 0;

    // What comes after the end asked for is not told.
    if (watch->until_ms > 0 && g_get_real_time () / 1000 >= watch->until_ms)
        return;
    if (text == NULL || !json_parser_load_from_data (parser, text, -1, NULL))
        return;
    root = json_parser_get_root (parser);
    post = root != NULL && JSON_NODE_HOLDS_OBJECT (root) ? mm_json_post (json_node_get_object (root)) : NULL;
    if (post == NULL)
        return;
    // The ones mentioned, as the server counts them for its notifications: JSON in a string
    if (mentions != NULL)
    {
        g_autoptr (JsonParser) list = json_parser_new ();

        if (json_parser_load_from_data (list, mentions, -1, NULL) && ctl_array (list) != NULL)
            for (guint i = 0; i < json_array_get_length (ctl_array (list)); i++)
                mentioned |= g_strcmp0 (json_array_get_string_element (ctl_array (list), i), watch->me) == 0;
    }
    // A webhook of the user posts as the user: what it says is not the user's own.
    if ((g_strcmp0 (post->user_id, watch->me) != 0 || post->webhook) && post->id != NULL
        && (!watch->mentions_only || mentioned || direct))
    {
        g_autofree char *whole = post_whole_text (post);
        g_autofree char *when = ctl_time (post->time_ms);
        g_autofree char *link = g_strdup_printf ("%s/_redirect/pl/%s", watch->base, post->id);
        g_autofree char *thread = g_strdup_printf ("%s/_redirect/pl/%s", watch->base,
                                                   post->root_id != NULL ? post->root_id : post->id);
        const char *author = post->named ? post->author : sender;
        const char *where = channel != NULL && *channel != '\0' ? channel : direct ? "direct message" : "?";

        if (watch->json)
        {
            g_autoptr (JsonBuilder) builder = json_builder_new ();
            g_autoptr (JsonGenerator) generator = json_generator_new ();
            g_autoptr (JsonNode) node = NULL;
            g_autofree char *out = NULL;

            json_builder_begin_object (builder);
            json_builder_set_member_name (builder, "server");
            json_builder_add_string_value (builder, watch->base);
            json_builder_set_member_name (builder, "id");
            json_builder_add_string_value (builder, post->id);
            json_builder_set_member_name (builder, "link");
            json_builder_add_string_value (builder, link);
            json_builder_set_member_name (builder, "thread");
            json_builder_add_string_value (builder, thread);
            json_builder_set_member_name (builder, "channel");
            json_builder_add_string_value (builder, where);
            json_builder_set_member_name (builder, "channel_id");
            json_builder_add_string_value (builder, post->channel_id);
            json_builder_set_member_name (builder, "author");
            json_builder_add_string_value (builder, author);
            json_builder_set_member_name (builder, "time");
            json_builder_add_int_value (builder, post->time_ms);
            json_builder_set_member_name (builder, "mentioned");
            json_builder_add_boolean_value (builder, mentioned);
            json_builder_set_member_name (builder, "direct");
            json_builder_add_boolean_value (builder, direct);
            json_builder_set_member_name (builder, "text");
            json_builder_add_string_value (builder, whole);
            json_builder_end_object (builder);
            node = json_builder_get_root (builder);
            json_generator_set_root (generator, node);
            out = json_generator_to_data (generator, NULL);
            // One line for each: what reads it takes each as it comes.
            printf ("%s\n", out);
        }
        else
        {
            g_autofree char *line = g_utf8_validate (whole, -1, NULL)
                ? g_utf8_substring (whole, 0, MIN (300, g_utf8_strlen (whole, -1))) : g_strdup ("?");

            g_strdelimit (line, "\n\t", ' ');
            ctl_print ("%s  %s  %s  %s%s%s%s%s\n  %s\n", when, where, author != NULL ? author : "?", link,
                       post->root_id != NULL ? " (reply in the thread " : "", post->root_id != NULL ? thread : "",
                       post->root_id != NULL ? ")" : "", mentioned ? "  [mentions you]" : direct ? "  [direct]" : "",
                       line);
        }
        // Written nowhere, it would be lost: watch ends, and says so.
        if (fflush (stdout) != 0 || ferror (stdout))
        {
            (void) ctl_fail ("the messages cannot be written: %s", g_strerror (errno));
            ctl_watch_output_failed = TRUE;
        }
    }
    post_free (post);
}

/* --------------------------------------------------------------------------------------------- */

static void
ctl_watch_event (ws_event_t event, const char *text, void *data)
{
    ctl_watch_t *watch = data;
    g_autoptr (JsonParser) parser = NULL;
    JsonObject *root;
    JsonNode *node;
    const char *name;

    switch (event)
    {
    case WS_RETRYING:
        // What comes meanwhile is not told: mentions --since tells it after.
        if (watch->signed_in)
            fprintf (stderr, "turbomost ctl watch: %s: the connection broke; connecting again\n", watch->base);
        else if (!watch->ever && !watch->told)
        {
            fprintf (stderr, "turbomost ctl watch: %s: the WebSocket does not connect; trying again\n", watch->base);
            watch->told = TRUE;
        }
        watch->signed_in = FALSE;
        return;
    case WS_REJECTED:
    case WS_UNAVAILABLE:
        (void) ctl_fail ("%s: the WebSocket %s", watch->base, event == WS_REJECTED ? "refused the sign-in"
                                                                                  : "cannot be had");
        watch->failed = TRUE;
        // Not tried again and again with what was refused
        ws_worker_stop (watch->ws);
        return;
    case WS_TEXT:
        break;
    default:
        return;
    }
    parser = json_parser_new ();
    if (text == NULL || !json_parser_load_from_data (parser, text, -1, NULL))
        return;
    root = ctl_object (parser);
    if (root == NULL)
        return;
    // The answer to the sign-in
    if (mm_json_integer (root, "seq_reply") == 1)
    {
        if (g_strcmp0 (mm_json_string (root, "status"), "OK") != 0)
        {
            (void) ctl_fail ("%s: the WebSocket refused the sign-in", watch->base);
            watch->failed = TRUE;
            ws_worker_stop (watch->ws);
        }
        else
        {
            // On stderr: what is on stdout is the messages alone.
            fprintf (stderr, "turbomost ctl watch: listening to %s\n", watch->base);
            watch->signed_in = TRUE;
            watch->ever = TRUE;
        }
        return;
    }
    name = mm_json_string (root, "event");
    node = json_object_get_member (root, "data");
    if (g_strcmp0 (name, "posted") == 0 && node != NULL && JSON_NODE_HOLDS_OBJECT (node))
        ctl_watch_posted (watch, json_node_get_object (node));
}

/* --------------------------------------------------------------------------------------------- */

/* The messages as they come, until stopped or @until_ms: of all servers or of @server */
static int
ctl_watch (const char *server, gboolean mentions_only, gint64 until_ms, gboolean json)
{
    g_autoptr (GPtrArray) hosts = servers_load ();
    GPtrArray *watches = g_ptr_array_new ();
    struct sigaction action = { 0 };
    int failed = 0;
    guint alive;

    for (guint k = 0; k < hosts->len; k++)
    {
        ctl_target_t target = { 0 };
        g_autoptr (JsonParser) me = NULL;
        g_autofree char *token = NULL;
        ctl_watch_t *watch;
        const char *id;

        if (server != NULL && !servers_same (g_ptr_array_index (hosts, k), server))
            continue;
        // The end asked for may come while a server is slow to answer.
        if (until_ms > 0 && g_get_real_time () / 1000 >= until_ms)
            break;
        target.host = g_strdup (g_ptr_array_index (hosts, k));
        target.token = servers_token_file (target.host);
        me = ctl_call (&target, "GET", "/users/me", NULL);
        id = ctl_object (me) != NULL ? mm_json_string (ctl_object (me), "id") : NULL;
        token = id != NULL ? mm_api_read_token (target.token, NULL) : NULL;
        if (id == NULL || token == NULL || !g_str_has_prefix (target.host, "https://"))
        {
            failed++;
            ctl_target_free (&target);
            continue;
        }
        watch = g_new0 (ctl_watch_t, 1);
        watch->base = ctl_link_base (target.host);
        watch->me = g_strdup (id);
        watch->mentions_only = mentions_only;
        watch->json = json;
        watch->until_ms = until_ms;
        watch->url = g_strdup_printf ("wss://%s/api/v4/websocket", watch->base + strlen ("https://"));
        watch->challenge = mm_json_ws_challenge (token);
        g_ptr_array_add (watches, watch);
        ctl_target_free (&target);
    }
    // All at once, once each server has told who the user is: none waits for the questions to another
    for (guint k = 0; k < watches->len; k++)
    {
        ctl_watch_t *watch = g_ptr_array_index (watches, k);

        watch->ws = ws_worker_new (watch->url, watch->challenge, ctl_watch_event, watch);
        if (watch->ws == NULL)
        {
            (void) ctl_fail ("%s: the WebSocket cannot be had", watch->base);
            watch->failed = TRUE;
        }
    }
    if (watches->len == 0 && failed == 0)
        failed += ctl_fail (server != NULL ? "turbomost is not signed in to %s" : "turbomost is signed in to no server%s",
                            server != NULL ? server : "");
    // Ctrl-C or kill end it, as a stop asked for
    action.sa_handler = ctl_watch_signal;
    sigemptyset (&action.sa_mask);
    (void) sigaction (SIGINT, &action, NULL);
    (void) sigaction (SIGTERM, &action, NULL);
    for (;;)
    {
        alive = 0;
        for (guint k = 0; k < watches->len; k++)
            alive += !((ctl_watch_t *) g_ptr_array_index (watches, k))->failed;
        const gint64 now_ms = g_get_real_time () / 1000;

        if (ctl_watch_stop || ctl_watch_output_failed || alive == 0 || (until_ms > 0 && now_ms >= until_ms))
            break;
        // No longer than to the end asked for
        (void) tty_wait_select_channels (until_ms > 0 ? MIN (G_USEC_PER_SEC, (until_ms - now_ms) * 1000)
                                                      : G_USEC_PER_SEC);
    }
    for (guint k = 0; k < watches->len; k++)
    {
        ctl_watch_t *watch = g_ptr_array_index (watches, k);

        // One that never listened did not do what was asked.
        if (!watch->failed && !watch->ever)
            failed += ctl_fail ("%s: the WebSocket never connected", watch->base);
        failed += watch->failed;
        if (watch->ws != NULL)
            ws_worker_free (watch->ws);
        g_free (watch->url);
        g_free (watch->challenge);
        g_free (watch->base);
        g_free (watch->me);
        g_free (watch);
    }
    g_ptr_array_free (watches, TRUE);
    return failed != 0 || ctl_watch_output_failed ? 1 : 0;
}

/* --------------------------------------------------------------------------------------------- */

/* One put off, by the ID scheduled shows, kept here or on a server: another time with @when, another
   text with @given, or taken away with @remove */
static int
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

/* What each command takes: its options, and the words after it; a conversation first for @target */
typedef struct
{
    const char *name;
    const char *options;  // " limit files " and so on, with a space around each
    int least, most;      // the words after the command
    gboolean target;
    const char *words;    // told when they are not there
} ctl_command_t;

static const ctl_command_t ctl_commands[] = {
    { "read", " limit files json server team ", 1, 1, TRUE, "which conversation?" },
    { "draft", " file text server team ", 1, 1, TRUE, "which conversation?" },
    { "schedule", " at file text server team ", 1, 1, TRUE, "which conversation?" },
    { "scheduled", " server json ", 0, 0, FALSE, NULL },
    { "reschedule", " at text server ", 1, 1, FALSE, "which one? Its ID is in turbomost ctl scheduled." },
    { "unschedule", " server ", 1, 1, FALSE, "which one? Its ID is in turbomost ctl scheduled." },
    { "react", " remove ", 2, 2, TRUE, "give the link to the message and the emoji" },
    { "send", " file text yes server team ", 1, 1, TRUE, "which conversation?" },
    { "edit", " text ", 1, 1, TRUE, "give the link to your message" },
    { "mentions", " server since limit json ", 0, 0, FALSE, NULL },
    { "search", " server since limit json ", 1, 1, FALSE, "what to look for? Give the words in one argument." },
    { "unread", " server json ", 0, 0, FALSE, NULL },
    { "threads", " unread server limit json ", 0, 0, FALSE, NULL },
    { "mark-read", " server team ", 1, 1, TRUE, "which conversation?" },
    { "who", " server json ", 1, 1, FALSE, "whom? Give @name" },
    { "status", " custom emoji until clear server ", 0, 1, FALSE, NULL },
    { "watch", " mentions until server json ", 0, 0, FALSE, NULL },
};

/* --------------------------------------------------------------------------------------------- */
/*** public functions ****************************************************************************/
/* --------------------------------------------------------------------------------------------- */

int
ctl_main (int argc, char **argv)
{
    int limit = G_MININT;  // not given
    gboolean files = FALSE, json = FALSE, remove = FALSE, yes = FALSE, unread_only = FALSE;
    g_autofree char *text = NULL;
    g_autofree char *at = NULL;
    g_autofree char *server = NULL;
    g_autofree char *team = NULL;
    g_autofree char *since = NULL;
    g_autofree char *custom = NULL;
    g_autofree char *emoji = NULL;
    g_autofree char *until = NULL;
    gboolean clear = FALSE;
    gboolean mentions_only = FALSE;
    g_auto (GStrv) paths = NULL;
    const GOptionEntry entries[] = {
        { "limit", 0, 0, G_OPTION_ARG_INT, &limit, "Messages of a channel to read", "N" },
        { "files", 0, 0, G_OPTION_ARG_NONE, &files, "Download the files, and tell where they are", NULL },
        { "json", 0, 0, G_OPTION_ARG_NONE, &json, "Answer in JSON", NULL },
        { "text", 0, 0, G_OPTION_ARG_STRING, &text, "The text, in place of stdin", "TEXT" },
        { "at", 0, 0, G_OPTION_ARG_STRING, &at, "When to send", "WHEN" },
        { "file", 0, 0, G_OPTION_ARG_FILENAME_ARRAY, &paths, "A file to send with it", "PATH" },
        { "server", 0, 0, G_OPTION_ARG_STRING, &server, "The server, for ~channel and @user", "HOST" },
        { "team", 0, 0, G_OPTION_ARG_STRING, &team, "The team of ~channel", "NAME" },
        { "remove", 0, 0, G_OPTION_ARG_NONE, &remove, "Take the reaction away", NULL },
        { "yes", 0, 0, G_OPTION_ARG_NONE, &yes, "Send with no question", NULL },
        { "since", 0, 0, G_OPTION_ARG_STRING, &since, "From when", "SINCE" },
        { "unread", 0, 0, G_OPTION_ARG_NONE, &unread_only, "Only those with something not read", NULL },
        { "custom", 0, 0, G_OPTION_ARG_STRING, &custom, "The custom status", "TEXT" },
        { "emoji", 0, 0, G_OPTION_ARG_STRING, &emoji, "The emoji of the custom status", "EMOJI" },
        { "until", 0, 0, G_OPTION_ARG_STRING, &until, "Until when", "WHEN" },
        { "clear", 0, 0, G_OPTION_ARG_NONE, &clear, "Take the custom status away", NULL },
        { "mentions", 0, 0, G_OPTION_ARG_NONE, &mentions_only, "Only the mentions and direct messages", NULL },
        { NULL, 0, 0, G_OPTION_ARG_NONE, NULL, NULL, NULL },
    };
    g_autoptr (GOptionContext) context = g_option_context_new ("COMMAND [TARGET]");
    g_autoptr (GError) error = NULL;
    ctl_target_t target = { 0 };
    const ctl_command_t *command = NULL;
    gint64 from;  // of --since, a day ago by default
    gint64 until_ms = 0;  // of --until, 0 for none
    int code;

    g_option_context_add_main_entries (context, entries, NULL);
    g_option_context_set_help_enabled (context, FALSE);
    // GLib takes --yes=false for --yes: what sends at once is the word alone. The value of an option
    // is not one, as the text of --text.
    for (int i = 1; i < argc && strcmp (argv[i], "--") != 0; i++)
    {
        static const char *const valued[] = { "--text", "--at", "--file", "--server", "--team", "--limit", "--since",
                                              "--custom", "--emoji", "--until" };
        static const char *const flags[] = { "--yes=", "--remove=", "--json=", "--files=", "--unread=", "--clear=",
                                             "--mentions=" };
        gboolean value_next = FALSE;

        for (guint k = 0; k < G_N_ELEMENTS (valued); k++)
            value_next |= strcmp (argv[i], valued[k]) == 0;
        if (value_next)
        {
            i++;
            continue;
        }
        for (guint k = 0; k < G_N_ELEMENTS (flags); k++)
            if (g_str_has_prefix (argv[i], flags[k]))
            {
                fprintf (stderr, "turbomost ctl: %s: give the option alone, with no value\n%s", argv[i], CTL_USAGE);
                return 2;
            }
    }
    // The emoji -1 is not an option: as :-1: it is not taken for one.
    if (argc > 1 && strcmp (argv[1], "react") == 0)
        for (int i = 2; i < argc; i++)
            if (strcmp (argv[i], "-1") == 0)
                argv[i] = (char *) ":-1:";
    if (!g_option_context_parse (context, &argc, &argv, &error) || argc < 2)
    {
        if (error != NULL)
            fprintf (stderr, "turbomost ctl: %s\n", error->message);
        fputs (CTL_USAGE, stderr);
        return 2;
    }
    if (strcmp (argv[1], "help") == 0)
    {
        fputs (CTL_USAGE, stdout);
        return 0;
    }
    for (guint i = 0; i < G_N_ELEMENTS (ctl_commands) && command == NULL; i++)
        if (strcmp (argv[1], ctl_commands[i].name) == 0)
            command = &ctl_commands[i];
    if (command == NULL)
    {
        fprintf (stderr, "turbomost ctl: there is no command %s\n%s", argv[1], CTL_USAGE);
        return 2;
    }
    // Each command takes its own: one of another, as --files for --file, is a mistake, not ignored.
    {
        const char *given[] = { limit != G_MININT ? " limit " : NULL, files ? " files " : NULL, json ? " json " : NULL,
                                text != NULL ? " text " : NULL, at != NULL ? " at " : NULL,
                                paths != NULL ? " file " : NULL, server != NULL ? " server " : NULL,
                                team != NULL ? " team " : NULL, remove ? " remove " : NULL, yes ? " yes " : NULL,
                                since != NULL ? " since " : NULL, unread_only ? " unread " : NULL,
                                custom != NULL ? " custom " : NULL, emoji != NULL ? " emoji " : NULL,
                                until != NULL ? " until " : NULL, clear ? " clear " : NULL,
                                mentions_only ? " mentions " : NULL };

        for (guint i = 0; i < G_N_ELEMENTS (given); i++)
            if (given[i] != NULL && strstr (command->options, given[i]) == NULL)
            {
                g_autofree char *option = g_strstrip (g_strdup (given[i]));

                fprintf (stderr, "turbomost ctl %s: --%s is not for this command\n%s", command->name, option,
                         CTL_USAGE);
                return 2;
            }
    }
    if (argc - 2 < command->least)
    {
        fprintf (stderr, "turbomost ctl %s: %s\n%s", command->name, command->words, CTL_USAGE);
        return 2;
    }
    if (argc - 2 > command->most)
    {
        fprintf (stderr, "turbomost ctl %s: %s is too much\n%s", command->name, argv[2 + command->most], CTL_USAGE);
        return 2;
    }
    if (strcmp (command->name, "reschedule") == 0 && at == NULL && text == NULL)
    {
        fprintf (stderr, "turbomost ctl reschedule: give --at, --text or both\n%s", CTL_USAGE);
        return 2;
    }
    // A reaction is on a message: nothing else is looked for, as a conversation with a person that
    // would be begun for it.
    if ((strcmp (command->name, "react") == 0 || strcmp (command->name, "edit") == 0)
        && !ctl_is_message_link (argv[2]))
    {
        fprintf (stderr, "turbomost ctl %s: %s is not a link to a message (https://host/team/pl/ID, as read "
                 "prints)\n", command->name, argv[2]);
        return 2;
    }
    // --since not understood is a word not understood: 2, before any server is asked
    if (since != NULL)
    {
        g_autoptr (GDateTime) now = g_date_time_new_now_local ();

        from = ctl_parse_since (since, now);
        if (from < 0)
        {
            fprintf (stderr, "turbomost ctl: --since %s is not a time: 30m, 2h, 1d, DD.MM, DD.MM.YYYY, "
                     "YYYY-MM-DD\n", since);
            return 2;
        }
    }
    else
        from = g_get_real_time () / 1000 - 86400000;
    // The status and its options, understood before any server is asked
    if (strcmp (command->name, "status") == 0)
    {
        static const char *const states[] = { "online", "away", "dnd", "offline" };
        gboolean known = argc < 3;

        for (guint i = 0; !known && i < G_N_ELEMENTS (states); i++)
            known = strcmp (argv[2], states[i]) == 0;
        if (!known)
        {
            fprintf (stderr, "turbomost ctl status: %s is none of online, away, dnd, offline\n%s", argv[2], CTL_USAGE);
            return 2;
        }
        if (clear && custom != NULL)
        {
            fprintf (stderr, "turbomost ctl status: --clear or --custom, not both\n%s", CTL_USAGE);
            return 2;
        }
        if ((emoji != NULL && custom == NULL) || (until != NULL && custom == NULL && (argc < 3 || strcmp (argv[2], "dnd") != 0)))
        {
            fprintf (stderr, "turbomost ctl status: --emoji goes with --custom, --until with --custom or dnd\n%s",
                     CTL_USAGE);
            return 2;
        }
        if (emoji != NULL)
        {
            g_autofree char *name = ctl_emoji_name (emoji);

            if (name == NULL)
            {
                fprintf (stderr, "turbomost ctl status: %s is not an emoji\n%s", emoji, CTL_USAGE);
                return 2;
            }
            g_free (emoji);
            emoji = g_steal_pointer (&name);
        }
        if (until != NULL)
        {
            g_autoptr (GDateTime) now = g_date_time_new_now_local ();

            until_ms = ctl_parse_when (until, now);
            if (until_ms <= g_date_time_to_unix (now) * 1000)
            {
                fprintf (stderr, "turbomost ctl status: --until %s is not a time to come\n%s", until, CTL_USAGE);
                return 2;
            }
        }
    }
    // The end of watch, a time to come
    if (strcmp (command->name, "watch") == 0 && until != NULL)
    {
        g_autoptr (GDateTime) now = g_date_time_new_now_local ();

        until_ms = ctl_parse_when (until, now);
        if (until_ms <= g_date_time_to_unix (now) * 1000)
        {
            fprintf (stderr, "turbomost ctl watch: --until %s is not a time to come\n%s", until, CTL_USAGE);
            return 2;
        }
    }
    // A name not given is a word not understood: 2
    if (strcmp (command->name, "who") == 0 && (strcmp (argv[2], "@") == 0 || *argv[2] == '\0'))
    {
        fprintf (stderr, "turbomost ctl who: whom? Give @name\n%s", CTL_USAGE);
        return 2;
    }
    ctl_headless = headless_new ();
    if (ctl_headless == NULL)
        return ctl_fail ("turbomost needs a supported libcurl");
    if (strcmp (command->name, "scheduled") == 0)
        code = ctl_scheduled (server, json);
    else if (strcmp (command->name, "mentions") == 0)
        code = ctl_mentions (server, from, limit == G_MININT ? CTL_LIMIT : MAX (1, MIN (limit, 200)), json);
    else if (strcmp (command->name, "unread") == 0)
        code = ctl_unread (server, json);
    else if (strcmp (command->name, "who") == 0)
        code = ctl_who (argv[2], server, json);
    else if (strcmp (command->name, "watch") == 0)
        code = ctl_watch (server, mentions_only, until_ms, json);
    else if (strcmp (command->name, "status") == 0)
        code = ctl_status (argc > 2 ? argv[2] : NULL, custom, emoji, until_ms, clear, server);
    else if (strcmp (command->name, "threads") == 0)
        code = ctl_threads (server, unread_only, limit == G_MININT ? CTL_LIMIT : MAX (1, MIN (limit, 200)), json);
    else if (strcmp (command->name, "search") == 0)
        code = ctl_search (argv[2], server, since != NULL ? from : -1,
                           limit == G_MININT ? CTL_LIMIT : MAX (1, MIN (limit, 200)), json);
    else if (strcmp (command->name, "reschedule") == 0 || strcmp (command->name, "unschedule") == 0)
        code = ctl_change_scheduled (argv[2], server, at, text, strcmp (command->name, "unschedule") == 0);
    else if (!ctl_resolve (argv[2], server, team, &target))
        code = 1;
    else if (strcmp (command->name, "read") == 0)
        code = ctl_read (&target, argv[2], server, team, limit == G_MININT ? CTL_LIMIT : MAX (1, MIN (limit, 200)), files, json);
    else if (strcmp (command->name, "draft") == 0)
        code = ctl_draft (&target, paths, text);
    else if (strcmp (command->name, "react") == 0)
        code = ctl_react (&target, argv[3], remove);
    else if (strcmp (command->name, "send") == 0)
        code = ctl_send (&target, paths, text, yes);
    else if (strcmp (command->name, "edit") == 0)
        code = ctl_edit (&target, text);
    else if (strcmp (command->name, "mark-read") == 0)
        code = ctl_mark_read (&target);
    else
        code = ctl_schedule (&target, at, paths, text);
    ctl_target_free (&target);
    g_clear_pointer (&ctl_headless, headless_free);
    return code;
}

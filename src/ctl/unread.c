/* turbomost: turbomost ctl unread, threads and mark-read. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "private.h"

/* --------------------------------------------------------------------------------------------- */

static gint
ctl_unread_newest (gconstpointer a, gconstpointer b)
{
    const ctl_unread_t *x = *(const ctl_unread_t *const *) a;
    const ctl_unread_t *y = *(const ctl_unread_t *const *) b;

    return x->last_ms < y->last_ms ? 1 : x->last_ms > y->last_ms ? -1 : 0;
}

/* --------------------------------------------------------------------------------------------- */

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
int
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
int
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
int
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

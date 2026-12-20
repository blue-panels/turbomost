/* turbomost: turbomost ctl mentions and search. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "private.h"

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

static void
ctl_found_free (gpointer data)
{
    ctl_found_t *found = data;

    post_free (found->post);
    g_free (found);
}

/* --------------------------------------------------------------------------------------------- */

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
int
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
int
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

/* The messages of @answer, a list of them, found on @server */
static int
ctl_take_found (ctl_server_t *server, JsonParser *answer, GPtrArray *found, guint *count)
{
    g_autoptr (GPtrArray) posts = answer != NULL ? mm_json_posts (json_parser_get_root (answer), NULL) : NULL;

    if (posts == NULL)
        return 1;
    *count = posts->len;
    while (posts->len != 0)
    {
        post_t *post = g_ptr_array_steal_index (posts, 0);
        ctl_found_t *each;

        // One of no channel is not to be shown where it is.
        if (post->channel_id == NULL)
        {
            post_free (post);
            continue;
        }
        each = g_new0 (ctl_found_t, 1);
        each->post = post;
        each->server = server;
        g_ptr_array_add (found, each);
    }
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

/* The messages pinned to the channel of @target, newest first */
int
ctl_pinned (const ctl_target_t *target, int limit, gboolean json)
{
    int failed = 0;
    g_autoptr (GPtrArray) servers = ctl_servers_open (target->host, &failed);
    g_autoptr (GPtrArray) found = g_ptr_array_new_with_free_func (ctl_found_free);
    g_autofree char *part = g_uri_escape_string (target->channel_id, NULL, FALSE);
    g_autofree char *path = g_strdup_printf ("/channels/%s/pinned", part);
    ctl_server_t *server;
    g_autoptr (JsonParser) answer = NULL;
    guint count;

    if (servers == NULL)
        return 1;
    if (servers->len == 0)
        return ctl_fail ("%s: not signed in to it", target->host);
    server = g_ptr_array_index (servers, 0);
    answer = ctl_call (&server->target, "GET", path, NULL);
    failed += ctl_take_found (server, answer, found, &count);
    ctl_print_found (servers, found, limit, FALSE, json, &failed);
    return failed != 0 ? 1 : 0;
}

/* --------------------------------------------------------------------------------------------- */

/* The messages the user saved, of all servers or of @server, newest first */
int
ctl_saved (const char *server, int limit, gboolean json)
{
    int failed = 0;
    g_autoptr (GPtrArray) servers = ctl_servers_open (server, &failed);
    g_autoptr (GPtrArray) found = g_ptr_array_new_with_free_func (ctl_found_free);

    if (servers == NULL)
        return 1;
    for (guint k = 0; k < servers->len; k++)
    {
        ctl_server_t *each = g_ptr_array_index (servers, k);
        g_autofree char *me = g_uri_escape_string (each->me, NULL, FALSE);
        const int per_page = 60;

        // A page at a time, as many as the limit takes
        for (int page = 0; page * per_page < limit; page++)
        {
            g_autofree char *path = g_strdup_printf ("/users/%s/posts/flagged?page=%d&per_page=%d", me, page,
                                                     per_page);
            g_autoptr (JsonParser) answer = ctl_call (&each->target, "GET", path, NULL);
            guint count = 0;

            if (ctl_take_found (each, answer, found, &count) != 0)
            {
                failed++;
                break;
            }
            if (count < (guint) per_page)
                break;
        }
    }
    ctl_print_found (servers, found, limit, FALSE, json, &failed);
    return failed != 0 ? 1 : 0;
}

/* turbomost: turbomost ctl read. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "private.h"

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

int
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

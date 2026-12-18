/* turbomost: turbomost ctl watch. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "private.h"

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

/* --------------------------------------------------------------------------------------------- */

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
int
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
    // All at once, once each server has told who the user is: none waits for the questions to another.
    // A server slow to answer may have taken the time asked for: none then.
    for (guint k = 0; k < watches->len && !(until_ms > 0 && g_get_real_time () / 1000 >= until_ms); k++)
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

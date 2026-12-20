/* Exercise the REST session with scripted HTTP responses on the UI thread. */

#include <config.h>
#undef G_DISABLE_ASSERT

#include <glib/gstdio.h>

#include "src/mm/session.h"
#include "src/net/http-worker.h"
#include "src/net/ws-worker.h"
#include "src/net/http-file.h"

static ws_notify_fn ws_notify;
static void *ws_data;

ws_worker_t *
ws_worker_new (const char *url, const char *challenge, ws_notify_fn notify, void *data)
{
    g_assert_true (g_str_has_prefix (url, "wss://"));
    g_assert_nonnull (challenge);
    ws_notify = notify;
    ws_data = data;
    return NULL;
}

static char *ws_sent;

void
ws_worker_send (ws_worker_t *worker, const char *text)
{
    g_assert_null (worker);
    g_free (ws_sent);
    ws_sent = g_strdup (text);
}

void
ws_worker_stop (ws_worker_t *worker)
{
    g_assert_null (worker);
}

void
ws_worker_free (ws_worker_t *worker)
{
    g_assert_null (worker);
    ws_notify = NULL;
    ws_data = NULL;
}

struct http_worker_t
{
    http_worker_done_fn done;
    void *data;
    http_request_t *request;
    guint64 id;
    http_request_t *file;  // goes along with the request
    guint64 file_id;
};

static http_worker_t *worker;
static guint events[MM_POST + 1];
static const char *retry_after = "Retry-After: 120";

http_worker_t *
http_worker_new (const http_curl_t *curl, const char *spill_dir, gint quota,
                 http_worker_done_fn done, void *data, GError **error)
{
    (void) curl;
    (void) spill_dir;
    (void) quota;
    (void) error;
    worker = g_new0 (http_worker_t, 1);
    worker->done = done;
    worker->data = data;
    return worker;
}

void
http_worker_free (http_worker_t *w)
{
    g_assert_true (w == worker);
    http_request_free (w->request);
    http_request_free (w->file);
    g_free (w);
    worker = NULL;
}

void
http_worker_start (http_worker_t *w, guint64 id, http_request_t *request)
{
    if (strstr (request->url, "/api/v4/files") != NULL)
    {
        g_assert_null (w->file);
        w->file = request;
        w->file_id = id;
        return;
    }
    g_assert_null (w->request);
    w->request = request;
    w->id = id;
}

static void
done_free (gpointer data)
{
    http_done_t *result = data;

    http_response_free (result->response);
    g_free (result);
}

static void
notify (mm_event_t event, channel_t *channel, void *data)
{
    (void) channel;
    (void) data;
    events[event]++;
}

#define SAVED_PATH "/users/me/preferences/flagged_post"
#define EMOJI_PATH "/emoji?page=0&per_page=200&sort=name"

static void
respond (const char *method, const char *path, int status, const char *body)
{
    g_autofree char *url = g_strconcat ("https://mattermost.invalid/api/v4", path, (char *) NULL);
    const gboolean file = g_str_has_prefix (path, "/files");
    http_request_t **request = file ? &worker->file : &worker->request;
    GPtrArray *done = g_ptr_array_new_with_free_func (done_free);
    http_body_kept_t *quota = http_body_kept_new (1024 * 1024);
    http_done_t *result = g_new0 (http_done_t, 1);

    // The saved messages and the custom emoji are asked for once the chat is there, the saved ones
    // after a break too: answered here for the tests that are not of them.
    while (!file && *request != NULL)
    {
        const char *asked = g_str_has_suffix ((*request)->url, SAVED_PATH) ? SAVED_PATH
            : g_str_has_suffix ((*request)->url, EMOJI_PATH) ? EMOJI_PATH : NULL;

        if (asked == NULL || strcmp (path, asked) == 0)
            break;
        respond ("GET", asked, 200, "[]");
    }
    g_assert_nonnull (*request);
    g_assert_cmpstr ((*request)->method, ==, method);
    g_assert_cmpstr ((*request)->url, ==, url);
    g_clear_pointer (request, http_request_free);

    result->id = file ? worker->file_id : worker->id;
    result->response = http_response_new (quota);
    result->response->state = HTTP_STATE_COMPLETE;
    result->response->status = status;
    if (status == 429)
        http_response_header_line (result->response, retry_after, strlen (retry_after));
    g_assert_true (http_body_append (result->response->body, body, strlen (body), NULL, NULL));
    http_body_kept_unref (quota);
    g_ptr_array_add (done, result);
    worker->done (done, worker->data);
}

static char *
history_page (void)
{
    GString *page = g_string_new ("{\"order\":[");
    int i;

    for (i = 60; i >= 1; i--)
        g_string_append_printf (page, "%s\"p%d\"", i == 60 ? "" : ",", i);
    g_string_append (page, "],\"posts\":{");
    for (i = 1; i <= 60; i++)
        g_string_append_printf (page,
                                "%s\"p%d\":{\"id\":\"p%d\",\"user_id\":\"bob\","
                                "\"create_at\":1700000000999,\"message\":\"message %d\"}",
                                i == 1 ? "" : ",", i, i, i);
    return g_string_free (g_string_append (page, "}}"), FALSE);
}

static mm_session_t *
session_begin (const char *dir, const char *token)
{
    g_autoptr (GError) error = NULL;
    mm_session_t *session =
        mm_session_new ("https://mattermost.invalid", token, dir, notify, NULL, &error);

    g_assert_no_error (error);
    respond ("GET", "/users/me", 200,
             "{\"id\":\"me\",\"username\":\"ivan\",\"first_name\":\" Иван \",\"last_name\":\"петров\"}");
    respond ("GET", "/users/me/teams", 200, "[{\"id\":\"core\",\"display_name\":\"Core Team\"}]");
    respond ("GET", "/users/me/teams/core/channels", 200,
             "[{\"id\":\"general\",\"type\":\"O\",\"name\":\"general\",\"total_msg_count\":17},"
             "{\"id\":\"direct\",\"type\":\"D\",\"name\":\"me__bob\"}]");
    return session;
}

/* The saved messages asked for once the events come, answered for the tests not of them */
static void
answer_saved (void)
{
    if (worker->request != NULL && g_str_has_suffix (worker->request->url, EMOJI_PATH))
        respond ("GET", EMOJI_PATH, 200, "[]");
    if (worker->request != NULL && g_str_has_suffix (worker->request->url, SAVED_PATH))
        respond ("GET", SAVED_PATH, 200, "[]");
}

static channel_t *
session_finish (mm_session_t *session)
{
    respond ("POST", "/users/ids", 200, "[{\"id\":\"bob\",\"username\":\"robert\"}]");
    respond ("GET", "/users/me/teams/core/channels/members", 200,
             "[{\"channel_id\":\"general\",\"msg_count\":11}]");
    respond ("GET", "/users/me/preferences/flagged_post", 200, "[]");
    ws_notify (WS_CONNECTING, NULL, ws_data);
    ws_notify (WS_TEXT, "{\"seq_reply\":1,\"status\":\"OK\"}", ws_data);
    answer_saved ();
    return g_ptr_array_index ((GPtrArray *) mm_session_channels (session), 0);
}

static void
ws_reconnect (void)
{
    ws_notify (WS_RETRYING, NULL, ws_data);
    ws_notify (WS_TEXT, "{\"seq_reply\":1,\"status\":\"OK\"}", ws_data);
}

/* The same channels after a break of the connection */
static void
relist (void)
{
    respond ("GET", "/users/me/teams/core/channels", 200,
             "[{\"id\":\"general\",\"type\":\"O\",\"name\":\"general\"},"
             "{\"id\":\"direct\",\"type\":\"D\",\"name\":\"me__bob\"}]");
    respond ("GET", "/users/me/preferences/flagged_post", 200, "[]");
}

static void
test_membership (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    const GPtrArray *channels = mm_session_channels (session);
    const GPtrArray *choices;
    const channel_t *channel;
    const guint version = mm_session_version (session);
    gboolean busy;
    gsize len;
    const char *body;

    memset (events, 0, sizeof (events));

    // The first message of someone new brings the channel.
    ws_notify (WS_TEXT, "{\"event\":\"posted\",\"data\":{\"post\":\"{"
               "\\\"id\\\":\\\"hi\\\",\\\"channel_id\\\":\\\"new\\\",\\\"user_id\\\":\\\"eve\\\","
               "\\\"create_at\\\":1700000001000,\\\"message\\\":\\\"hi\\\"}\"}}", ws_data);
    // The event of the channel itself asks for nothing more.
    ws_notify (WS_TEXT, "{\"event\":\"direct_added\",\"data\":{},\"broadcast\":{\"channel_id\":\"new\"}}",
               ws_data);
    respond ("GET", "/channels/new/members/me", 200,
             "{\"channel_id\":\"new\",\"msg_count\":0,\"mention_count\":1}");
    respond ("GET", "/channels/new", 200,
             "{\"id\":\"new\",\"team_id\":\"\",\"type\":\"D\",\"name\":\"eve__me\",\"total_msg_count\":1}");
    respond ("POST", "/users/ids", 200, "[{\"id\":\"eve\",\"username\":\"eva\"}]");
    g_assert_null (worker->request);
    g_assert_cmpuint (channels->len, ==, 3);
    channel = g_ptr_array_index ((GPtrArray *) channels, 2);
    g_assert_cmpstr (channel->name, ==, "eva");
    g_assert_cmpstr (channel->team_id, ==, "core");
    g_assert_cmpint (channel->unread, ==, 1);
    g_assert_cmpint (channel->mentions, ==, 1);
    g_assert_cmpuint (mm_session_version (session), !=, version);
    g_assert_cmpuint (events[MM_OPENED], ==, 0);
    g_assert_cmpuint (events[MM_NOTICE], ==, 1);

    // Others come and go.
    ws_notify (WS_TEXT, "{\"event\":\"user_added\",\"data\":{\"user_id\":\"bob\"},"
               "\"broadcast\":{\"channel_id\":\"other\"}}", ws_data);
    ws_notify (WS_TEXT, "{\"event\":\"user_removed\",\"data\":{\"user_id\":\"bob\"},"
               "\"broadcast\":{\"channel_id\":\"general\"}}", ws_data);
    g_assert_null (worker->request);
    g_assert_cmpuint (channels->len, ==, 3);

    // A channel the user is not in is not added, and the refusal is no end of the session.
    ws_notify (WS_TEXT, "{\"event\":\"user_added\",\"data\":{\"user_id\":\"me\"},"
               "\"broadcast\":{\"channel_id\":\"other\"}}", ws_data);
    respond ("GET", "/channels/other/members/me", 403, "{}");
    g_assert_cmpuint (channels->len, ==, 3);
    g_assert_true (mm_session_ready (session));

    // Every letter is a search, and only the last one waits for its turn.
    mm_session_find (session, FALSE, "d");
    mm_session_find (session, FALSE, "de");
    mm_session_find (session, FALSE, "dev");
    respond ("POST", "/teams/core/channels/search", 200, "[{\"id\":\"d\",\"type\":\"O\",\"name\":\"d\"}]");
    choices = mm_session_choices (session, &busy);
    g_assert_true (busy);
    g_assert_cmpuint (choices->len, ==, 0);
    respond ("POST", "/teams/core/channels/search", 200,
             "[{\"id\":\"dev\",\"type\":\"O\",\"name\":\"dev\",\"display_name\":\"Dev\"},"
             "{\"id\":\"old\",\"type\":\"O\",\"name\":\"old\",\"delete_at\":5}]");
    g_assert_null (worker->request);
    choices = mm_session_choices (session, &busy);
    g_assert_false (busy);
    g_assert_cmpuint (choices->len, ==, 1);
    g_assert_cmpstr (((const mm_choice_t *) g_ptr_array_index ((GPtrArray *) choices, 0))->label, ==, "Dev");

    mm_session_join (session, "dev");
    body = g_bytes_get_data (worker->request->body, &len);
    g_assert_cmpmem (body, len, "{\"user_id\":\"me\"}", strlen ("{\"user_id\":\"me\"}"));
    respond ("POST", "/channels/dev/members", 201, "{\"channel_id\":\"dev\"}");
    ws_notify (WS_TEXT, "{\"event\":\"user_added\",\"data\":{\"user_id\":\"me\"},"
               "\"broadcast\":{\"channel_id\":\"dev\"}}", ws_data);
    respond ("GET", "/channels/dev/members/me", 200, "{\"channel_id\":\"dev\",\"msg_count\":7}");
    respond ("GET", "/channels/dev", 200,
             "{\"id\":\"dev\",\"team_id\":\"core\",\"type\":\"O\",\"name\":\"dev\",\"total_msg_count\":7}");
    g_assert_null (worker->request);
    g_assert_cmpuint (events[MM_OPENED], ==, 1);
    g_assert_cmpuint (channels->len, ==, 4);
    // One that is in the list is only opened.
    mm_session_join (session, "dev");
    g_assert_null (worker->request);
    g_assert_cmpuint (events[MM_OPENED], ==, 2);

    // A name with no Latin letters gets an address all the same.
    mm_session_create (session, "core", "\320\237\320\273\320\260\320\275", TRUE);
    body = g_bytes_get_data (worker->request->body, &len);
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "\"name\":\"channel-"));
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "\"type\":\"P\""));
    respond ("POST", "/channels", 400, "{}");
    g_assert_cmpuint (events[MM_CHANNEL_FAILED], ==, 1);
    mm_session_create (session, "core", "Big  Plan!", FALSE);
    body = g_bytes_get_data (worker->request->body, &len);
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "\"name\":\"big-plan\""));
    respond ("POST", "/channels", 201, "{\"id\":\"plan\",\"team_id\":\"core\",\"type\":\"O\",\"name\":\"big-plan\"}");
    g_assert_cmpuint (events[MM_OPENED], ==, 3);

    mm_session_find (session, TRUE, "");
    g_assert_null (worker->request);
    mm_session_find (session, TRUE, "al");
    respond ("POST", "/users/search", 200,
             "[{\"id\":\"al\",\"username\":\"alex\",\"first_name\":\"Alex\",\"last_name\":\"Li\",\"nickname\":\"A\","
             "\"email\":\"alex@example.com\"}]");
    choices = mm_session_choices (session, &busy);
    g_assert_cmpstr (((const mm_choice_t *) g_ptr_array_index ((GPtrArray *) choices, 0))->label, ==,
                     "alex  Alex Li (A)");
    mm_session_direct (session, "al");
    body = g_bytes_get_data (worker->request->body, &len);
    g_assert_cmpmem (body, len, "[\"me\",\"al\"]", strlen ("[\"me\",\"al\"]"));
    respond ("POST", "/channels/direct", 201, "{\"id\":\"dm\",\"team_id\":\"\",\"type\":\"D\",\"name\":\"al__me\"}");
    g_assert_null (worker->request);
    g_assert_cmpuint (events[MM_OPENED], ==, 4);
    channel = g_ptr_array_index ((GPtrArray *) channels, channels->len - 1);
    // People go by the first name and the initial of the last one.
    g_assert_cmpstr (channel->name, ==, "Alex L.");
    // Over the messages the name is whole.
    g_assert_cmpstr (channel->title, ==, "Alex Li (alex@example.com)");

    // Left with a request for the channel waiting behind
    mm_session_leave (session, general);
    mm_session_thread (session, general, "p1");
    respond ("DELETE", "/channels/general/members/me", 200, "{}");
    g_assert_true (general->gone);
    g_assert_null (worker->request);
    g_assert_cmpuint (channels->len, ==, 5);
    ws_notify (WS_TEXT, "{\"event\":\"user_removed\",\"data\":{\"channel_id\":\"general\",\"remover_id\":\"me\"}}",
               ws_data);
    ws_notify (WS_TEXT, "{\"event\":\"user_removed\",\"data\":{\"channel_id\":\"dev\",\"remover_id\":\"bob\"}}",
               ws_data);
    g_assert_cmpuint (channels->len, ==, 4);
    ws_notify (WS_TEXT, "{\"event\":\"channel_deleted\",\"data\":{\"channel_id\":\"plan\"}}", ws_data);
    g_assert_cmpuint (channels->len, ==, 3);

    // What came and went while there was no connection
    ws_reconnect ();
    respond ("GET", "/users/me/teams/core/channels", 200,
             "[{\"id\":\"direct\",\"type\":\"D\",\"name\":\"me__bob\"},{\"id\":\"late\",\"type\":\"P\",\"name\":\"late\"}]");
    g_assert_cmpuint (channels->len, ==, 1);
    respond ("GET", "/channels/late/members/me", 200, "{\"channel_id\":\"late\",\"msg_count\":2}");
    respond ("GET", "/channels/late", 200,
             "{\"id\":\"late\",\"team_id\":\"core\",\"type\":\"P\",\"name\":\"late\",\"total_msg_count\":5}");
    channel = g_ptr_array_index ((GPtrArray *) channels, 1);
    g_assert_cmpint (channel->unread, ==, 3);
    g_assert_null (worker->request);
    mm_session_free (session);
}

static void
test_members (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    GString *page = g_string_new ("[");
    const member_t *member;

    memset (events, 0, sizeof (events));
    g_assert_null (general->members);

    // One request at a time for a channel
    mm_session_members (session, general);
    g_assert_true (mm_session_members_busy (session, general));
    mm_session_members (session, general);
    respond ("GET", "/users?in_channel=general&page=0&per_page=200", 200,
             "[{\"id\":\"zed\",\"username\":\"Zed\"},"
             "{\"id\":\"al\",\"username\":\"alex\",\"first_name\":\"Alex\",\"last_name\":\"Li\","
             "\"nickname\":\"A\"},"
             "{\"id\":\"old\",\"username\":\"old\",\"delete_at\":5}]");
    g_assert_null (worker->request);
    g_assert_false (mm_session_members_busy (session, general));
    g_assert_cmpuint (events[MM_PEOPLE], ==, 1);
    g_assert_cmpuint (general->members->len, ==, 2);
    member = g_ptr_array_index (general->members, 0);
    g_assert_cmpstr (member->id, ==, "al");
    g_assert_cmpstr (member->full_name, ==, "Alex Li (A)");
    member = g_ptr_array_index (general->members, 1);
    g_assert_cmpstr (member->name, ==, "Zed");
    g_assert_cmpstr (member->full_name, ==, "");

    // Someone else comes: the list is asked for again, and a full page has another behind it.
    ws_notify (WS_TEXT, "{\"event\":\"user_added\",\"data\":{\"user_id\":\"bob\"},"
               "\"broadcast\":{\"channel_id\":\"general\"}}", ws_data);
    for (int i = 0; i < 200; i++)
        g_string_append_printf (page, "%s{\"id\":\"u%03d\",\"username\":\"user%03d\"}",
                                i == 0 ? "" : ",", i, i);
    g_string_append (page, "]");
    respond ("GET", "/users?in_channel=general&page=0&per_page=200", 200, page->str);
    g_assert_cmpuint (events[MM_PEOPLE], ==, 1);
    g_assert_cmpuint (general->members->len, ==, 2);
    respond ("GET", "/users?in_channel=general&page=1&per_page=200", 200,
             "[{\"id\":\"bob\",\"username\":\"robert\"}]");
    g_assert_null (worker->request);
    g_assert_cmpuint (events[MM_PEOPLE], ==, 2);
    g_assert_cmpuint (general->members->len, ==, 201);
    member = g_ptr_array_index (general->members, 0);
    g_assert_cmpstr (member->name, ==, "robert");

    // A refusal leaves the list as it was, and the session goes on.
    mm_session_members (session, general);
    respond ("GET", "/users?in_channel=general&page=0&per_page=200", 403, "{}");
    g_assert_cmpuint (events[MM_PEOPLE], ==, 3);
    g_assert_cmpuint (general->members->len, ==, 201);
    g_assert_true (mm_session_ready (session));

    g_string_free (page, TRUE);
    mm_session_free (session);
}

static void
test_last_post (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    channel_t *direct = g_ptr_array_index ((GPtrArray *) mm_session_channels (session), 1);
    const gint64 before = g_get_real_time () / 1000;

    g_assert_cmpint (direct->last_post_ms, ==, 0);

    // A message that comes, and not one edited, is the newest.
    ws_notify (WS_TEXT, "{\"event\":\"posted\",\"data\":{\"post\":\"{"
               "\\\"id\\\":\\\"d1\\\",\\\"channel_id\\\":\\\"direct\\\",\\\"user_id\\\":\\\"bob\\\","
               "\\\"create_at\\\":1700000005000,\\\"message\\\":\\\"hi\\\"}\"}}", ws_data);
    g_assert_cmpint (direct->last_post_ms, ==, 1700000005000);
    ws_notify (WS_TEXT, "{\"event\":\"post_edited\",\"data\":{\"post\":\"{"
               "\\\"id\\\":\\\"d0\\\",\\\"channel_id\\\":\\\"direct\\\",\\\"user_id\\\":\\\"bob\\\","
               "\\\"create_at\\\":1700000009000,\\\"edit_at\\\":1700000009000,"
               "\\\"message\\\":\\\"old\\\"}\"}}", ws_data);
    g_assert_cmpint (direct->last_post_ms, ==, 1700000005000);

    // One sent from here is newer still.
    mm_session_select (session, direct);
    g_assert_true (mm_session_send (session, direct, "hello", NULL));
    g_assert_cmpint (direct->last_post_ms, >=, before);
    // The user too, and the mentions still name the handle.
    g_assert_cmpstr (((const post_t *) g_ptr_array_index (direct->posts, direct->posts->len - 1))->author,
                     ==, "Иван П.");
    g_assert_true (mm_session_notifies (session, general, "@ivan look", TRUE));
    g_assert_cmpint (general->last_post_ms, ==, 0);

    // What came while there was no connection
    mm_session_free (session);
    session = session_begin (dir, token);
    general = session_finish (session);
    ws_reconnect ();
    respond ("GET", "/users/me/teams/core/channels", 200,
             "[{\"id\":\"general\",\"type\":\"O\",\"name\":\"general\",\"last_post_at\":1700000007000},"
             "{\"id\":\"direct\",\"type\":\"D\",\"name\":\"me__bob\"}]");
    g_assert_cmpint (general->last_post_ms, ==, 1700000007000);
    mm_session_free (session);
}

static void
react_to (const char *post, const char *event, const char *user, const char *name)
{
    g_autofree char *reaction = g_strdup_printf ("{\"user_id\":\"%s\",\"post_id\":\"%s\",\"emoji_name\":\"%s\","
                                                 "\"create_at\":1700000005000}", user, post, name);
    g_autofree char *escaped = g_strescape (reaction, NULL);
    g_autofree char *text = g_strdup_printf ("{\"event\":\"%s\",\"data\":{\"reaction\":\"%s\"},"
                                             "\"broadcast\":{\"channel_id\":\"general\"}}", event, escaped);

    ws_notify (WS_TEXT, text, ws_data);
}

static void
react (const char *event, const char *user, const char *name)
{
    react_to ("q1", event, user, name);
}

static void
test_quotes_reactions (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    static const char post[] =
        "{\"id\":\"q1\",\"channel_id\":\"general\",\"user_id\":\"bob\",\"create_at\":1700000001000,"
        "\"message\":\"look\",\"metadata\":{"
        "\"embeds\":[{\"type\":\"opengraph\",\"data\":{}},{\"type\":\"permalink\",\"data\":{"
        "\"post\":{\"id\":\"p0\",\"user_id\":\"bob\",\"create_at\":1700000000000,\"message\":\"original\"},"
        "\"channel_display_name\":\"Town\"}}],"
        "\"reactions\":[{\"user_id\":\"me\",\"emoji_name\":\"+1\"},{\"user_id\":\"me\",\"emoji_name\":\"+1\"},{\"user_id\":\"bob\",\"emoji_name\":\"smile\"}]}}";
    g_autofree char *escaped = g_strescape (post, NULL);
    g_autofree char *posted = g_strdup_printf ("{\"event\":\"posted\",\"data\":{\"post\":\"%s\"},"
                                               "\"broadcast\":{\"channel_id\":\"general\"}}", escaped);
    const post_t *message;
    const post_reaction_t *reaction;

    memset (events, 0, sizeof (events));
    ws_notify (WS_TEXT, posted, ws_data);
    message = g_ptr_array_index (general->posts, general->posts->len - 1);
    g_assert_cmpstr (message->id, ==, "q1");

    // The message a link shows, its author by name
    g_assert_nonnull (message->quote);
    g_assert_cmpstr (message->quote->text, ==, "original");
    g_assert_cmpstr (message->quote->author, ==, "robert");
    g_assert_cmpstr (message->quote->channel, ==, "Town");
    g_assert_cmpint (message->quote->time_ms, ==, 1700000000000);

    g_assert_cmpuint (message->reactions->len, ==, 2);
    reaction = g_ptr_array_index (message->reactions, 0);
    g_assert_cmpstr (reaction->name, ==, "+1");
    g_assert_cmpstr (reaction->user_id, ==, "me");

    // Reactions come and go; one that comes twice is there once.
    react ("reaction_added", "bob", "+1");
    react ("reaction_added", "bob", "+1");
    g_assert_cmpuint (message->reactions->len, ==, 3);
    react ("reaction_removed", "me", "+1");
    g_assert_cmpuint (message->reactions->len, ==, 2);
    reaction = g_ptr_array_index (message->reactions, 1);
    g_assert_cmpstr (reaction->user_id, ==, "bob");
    g_assert_cmpstr (reaction->name, ==, "+1");
    // A copy of the post older than the reactions does not bring the old ones back.
    ws_notify (WS_TEXT, posted, ws_data);
    g_assert_cmpuint (message->reactions->len, ==, 2);
    reaction = g_ptr_array_index (message->reactions, 1);
    g_assert_cmpstr (reaction->user_id, ==, "bob");
    g_assert_cmpstr (reaction->name, ==, "+1");
    react ("reaction_removed", "bob", "+1");
    react ("reaction_removed", "bob", "smile");
    g_assert_null (message->reactions);
    g_assert_cmpuint (events[MM_POST], >=, 5);
    g_assert_null (worker->request);
    mm_session_free (session);
}

static void
test_locate (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    const char *post_id, *root_id;

    (void) session_finish (session);
    memset (events, 0, sizeof (events));

    // A reply of a channel: the channel and the root of its thread
    mm_session_locate (session, "r1");
    respond ("GET", "/posts/r1", 200,
             "{\"id\":\"r1\",\"channel_id\":\"direct\",\"root_id\":\"t1\",\"user_id\":\"bob\","
             "\"create_at\":1700000000000,\"message\":\"here\"}");
    g_assert_cmpuint (events[MM_LOCATED], ==, 1);
    g_assert_cmpstr (mm_session_located (session, &post_id, &root_id), ==, "direct");
    g_assert_cmpstr (post_id, ==, "r1");
    g_assert_cmpstr (root_id, ==, "t1");

    // One the user may not see is not found, and the session goes on.
    mm_session_locate (session, "x1");
    respond ("GET", "/posts/x1", 403, "{}");
    g_assert_cmpuint (events[MM_LOCATED], ==, 2);
    g_assert_null (mm_session_located (session, &post_id, &root_id));
    // It tells which one was not found.
    g_assert_cmpstr (post_id, ==, "x1");
    g_assert_true (mm_session_ready (session));
    g_assert_null (worker->request);
    mm_session_free (session);
}

/* A message of @user to @channel by the WebSocket */
static void
post_by_ws (const char *id, const char *channel, const char *user)
{
    g_autofree char *post = g_strdup_printf ("{\"id\":\"%s\",\"channel_id\":\"%s\",\"user_id\":\"%s\","
                                             "\"create_at\":1700000009000,\"message\":\"note\"}",
                                             id, channel, user);
    g_autofree char *escaped = g_strescape (post, NULL);
    g_autofree char *event = g_strdup_printf ("{\"event\":\"posted\",\"data\":{\"post\":\"%s\"},"
                                              "\"broadcast\":{\"channel_id\":\"%s\"}}", escaped, channel);

    ws_notify (WS_TEXT, event, ws_data);
}

static void
test_unseen (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    const GPtrArray *channels = mm_session_channels (session);
    channel_t *self;

    // The window away from the channel shown: no channel is seen, its messages are not read.
    general->unread = 0;
    mm_session_select (session, NULL);
    post_by_ws ("u1", "general", "bob");
    g_assert_cmpint (general->unread, ==, 1);
    g_assert_null (worker->request);

    // The channel of the user with themself comes with a first note.
    post_by_ws ("n0", "self", "me");
    respond ("GET", "/channels/self/members/me", 200, "{\"channel_id\":\"self\",\"msg_count\":1}");
    respond ("GET", "/channels/self", 200,
             "{\"id\":\"self\",\"team_id\":\"\",\"type\":\"D\",\"name\":\"me__me\",\"total_msg_count\":1}");
    g_assert_null (worker->request);
    self = g_ptr_array_index ((GPtrArray *) channels, channels->len - 1);
    g_assert_cmpstr (self->id, ==, "self");
    g_assert_cmpint (self->unread, ==, 0);

    // A note to oneself from another device is a message not read; it is told of only where every
    // message is.
    memset (events, 0, sizeof (events));
    post_by_ws ("n1", "self", "me");
    g_assert_cmpint (self->unread, ==, 1);
    g_assert_cmpuint (events[MM_NOTICE], ==, 0);
    self->notify = NOTIFY_ALL;
    post_by_ws ("n2", "self", "me");
    g_assert_cmpint (self->unread, ==, 2);
    g_assert_cmpuint (events[MM_NOTICE], ==, 1);
    // An own message in another channel is read.
    post_by_ws ("o1", "general", "me");
    g_assert_cmpint (general->unread, ==, 1);
    g_assert_null (worker->request);
    mm_session_free (session);
}

static void
post_event (const char *event, const char *post)
{
    g_autofree char *escaped = g_strescape (post, NULL);
    g_autofree char *text = g_strdup_printf ("{\"event\":\"%s\",\"data\":{\"post\":\"%s\"},"
                                             "\"broadcast\":{\"channel_id\":\"general\"}}", event, escaped);

    ws_notify (WS_TEXT, text, ws_data);
}

/* What a webhook sends is in the properties of the message, its name too. */
static void
test_attachments (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    const post_t *post;
    const post_attachment_t *a;
    g_autofree char *whole = NULL;

    post_event ("posted",
                "{\"id\":\"w1\",\"channel_id\":\"general\",\"user_id\":\"bob\",\"create_at\":1700000001000,"
                "\"message\":\"\",\"props\":{\"from_webhook\":\"true\",\"override_username\":\"Grafana\","
                "\"attachments\":[null,{},{\"color\":\"#D63232\",\"title\":\"[FIRING:1]\","
                "\"title_link\":\"https://g.example/1\",\"text\":\"Value: 1\",\"footer\":\"v13\","
                "\"fallback\":\"not shown\",\"fields\":[{},{\"title\":\"cloud\",\"value\":\"yazure\"},"
                "{\"title\":\"count\",\"value\":3,\"short\":true},null]},"
                "{\"fallback\":\"plain\",\"title\":null,\"fields\":null}]}}");
    post = g_ptr_array_index (general->posts, general->posts->len - 1);
    g_assert_cmpstr (post->id, ==, "w1");
    // The name of the user the webhook belongs to does not come back.
    g_assert_cmpstr (post->author, ==, "Grafana");
    g_assert_true (post->bot);
    g_assert_cmpuint (post->attachments->len, ==, 2);
    a = g_ptr_array_index (post->attachments, 0);
    g_assert_cmpstr (a->color, ==, "#D63232");
    g_assert_cmpstr (a->link, ==, "https://g.example/1");
    g_assert_cmpstr (a->text, ==, "Value: 1\n\n**cloud:** yazure\n**count:** 3");
    a = g_ptr_array_index (post->attachments, 1);
    g_assert_cmpstr (a->text, ==, "plain");
    whole = post_whole_text (post);
    g_assert_cmpstr (whole, ==, "[FIRING:1]\nValue: 1\n\n**cloud:** yazure\n**count:** 3\nv13\nplain");

    // An alert that is over is the same message edited.
    post_event ("post_edited",
                "{\"id\":\"w1\",\"channel_id\":\"general\",\"user_id\":\"bob\",\"create_at\":1700000001000,"
                "\"update_at\":1700000002000,\"message\":\"\",\"props\":{\"from_webhook\":\"true\","
                "\"override_username\":\"Grafana\",\"attachments\":[{\"color\":\"good\",\"text\":\"Resolved\"}]}}");
    g_assert_cmpuint (post->attachments->len, ==, 1);
    a = g_ptr_array_index (post->attachments, 0);
    g_assert_cmpstr (a->text, ==, "Resolved");
    g_assert_cmpstr (post->author, ==, "Grafana");

    // An edit may come under another name, or under that of the user.
    post_event ("post_edited",
                "{\"id\":\"w1\",\"channel_id\":\"general\",\"user_id\":\"bob\",\"create_at\":1700000001000,"
                "\"update_at\":1700000002100,\"message\":\"\",\"props\":{\"from_webhook\":\"true\","
                "\"override_username\":\"Alertmanager\",\"attachments\":[{\"text\":\"    code\\n    more\"}]}}");
    g_assert_cmpstr (post->author, ==, "Alertmanager");
    a = g_ptr_array_index (post->attachments, 0);
    // The spaces of code stay.
    g_assert_cmpstr (a->text, ==, "    code\n    more");
    post_event ("post_edited",
                "{\"id\":\"w1\",\"channel_id\":\"general\",\"user_id\":\"bob\",\"create_at\":1700000001000,"
                "\"update_at\":1700000002200,\"message\":\"plain\",\"props\":{}}");
    g_assert_cmpstr (post->author, ==, "robert");
    g_assert_false (post->bot);
    g_assert_null (post->attachments);

    // The page of a link, after the attachments; it is no part of the text.
    post_event ("posted",
                "{\"id\":\"l1\",\"channel_id\":\"general\",\"user_id\":\"bob\",\"create_at\":1700000002300,"
                "\"message\":\"see https://gh.example/pr/26\",\"props\":{\"attachments\":[{\"text\":\"bot\"}]},"
                "\"metadata\":{\"embeds\":[{\"type\":\"permalink\"},{\"type\":\"opengraph\",\"data\":{}},"
                "{\"type\":\"opengraph\",\"url\":\"https://gh.example/pr/26\",\"data\":{\"site_name\":\"GitHub\","
                "\"title\":\"Mark unread\",\"description\":\"a *b* [c] $5 &amp;\"}},"
                "{\"type\":\"opengraph\",\"data\":{\"url\":\"https://x.example\",\"title\":\"X\"}}]}}");
    post = g_ptr_array_index (general->posts, general->posts->len - 1);
    g_assert_cmpstr (post->id, ==, "l1");
    g_assert_cmpuint (post->attachments->len, ==, 3);
    a = g_ptr_array_index (post->attachments, 0);
    g_assert_false (a->preview);
    a = g_ptr_array_index (post->attachments, 1);
    g_assert_true (a->preview);
    g_assert_cmpstr (a->site, ==, "GitHub");
    g_assert_cmpstr (a->title, ==, "Mark unread");
    g_assert_cmpstr (a->link, ==, "https://gh.example/pr/26");
    // Plain text, which the feed shows as it is
    g_assert_cmpstr (a->text, ==, "a *b* [c] $5 &amp;");
    a = g_ptr_array_index (post->attachments, 2);
    g_assert_null (a->site);
    g_assert_cmpstr (a->link, ==, "https://x.example");
    g_assert_null (a->text);
    g_clear_pointer (&whole, g_free);
    whole = post_whole_text (post);
    g_assert_cmpstr (whole, ==, "see https://gh.example/pr/26\nbot");
    // A copy of the same time with none does not take them away, one with another page brings it.
    post_event ("posted",
                "{\"id\":\"l1\",\"channel_id\":\"general\",\"user_id\":\"bob\",\"create_at\":1700000002300,"
                "\"message\":\"see https://gh.example/pr/26\",\"props\":{\"attachments\":[{\"text\":\"bot\"}]}}");
    g_assert_cmpuint (post->attachments->len, ==, 3);
    post_event ("posted",
                "{\"id\":\"l1\",\"channel_id\":\"general\",\"user_id\":\"bob\",\"create_at\":1700000002300,"
                "\"message\":\"see https://gh.example/pr/26\",\"props\":{\"attachments\":[{\"text\":\"bot\"}]},"
                "\"metadata\":{\"embeds\":[{\"type\":\"opengraph\",\"data\":{\"title\":\"Merged\"}}]}}");
    g_assert_cmpuint (post->attachments->len, ==, 2);
    a = g_ptr_array_index (post->attachments, 0);
    g_assert_cmpstr (a->text, ==, "bot");
    a = g_ptr_array_index (post->attachments, 1);
    g_assert_cmpstr (a->title, ==, "Merged");
    // A late copy of the text before an edit does not bring back the page of its link.
    post_event ("post_edited",
                "{\"id\":\"l1\",\"channel_id\":\"general\",\"user_id\":\"bob\",\"create_at\":1700000002300,"
                "\"edit_at\":1700000002400,\"update_at\":1700000002400,\"message\":\"no link\"}");
    g_assert_null (post->attachments);
    post_event ("posted",
                "{\"id\":\"l1\",\"channel_id\":\"general\",\"user_id\":\"bob\",\"create_at\":1700000002300,"
                "\"update_at\":1700000002400,\"message\":\"see https://gh.example/pr/26\","
                "\"metadata\":{\"embeds\":[{\"type\":\"opengraph\",\"data\":{\"title\":\"Old\"}}]}}");
    g_assert_cmpstr (post->text, ==, "no link");
    g_assert_null (post->attachments);

    // One's own webhook brings news, which are not one's own words.
    general->unread = 0;
    post_event ("posted",
                "{\"id\":\"w3\",\"channel_id\":\"general\",\"user_id\":\"me\",\"create_at\":1700000002500,"
                "\"message\":\"built\",\"props\":{\"from_webhook\":\"true\",\"override_username\":\"C\\u001bI\"}}");
    post = g_ptr_array_index (general->posts, general->posts->len - 1);
    g_assert_cmpstr (post->id, ==, "w3");
    g_assert_null (strchr (post->author, '\033'));
    g_assert_cmpuint (general->unread, ==, 1);
    // The same for one that took no name
    post_event ("posted",
                "{\"id\":\"w4\",\"channel_id\":\"general\",\"user_id\":\"me\",\"create_at\":1700000002600,"
                "\"message\":\"built\",\"props\":{\"from_webhook\":\"true\"}}");
    g_assert_cmpuint (general->unread, ==, 2);

    // A bot has an account: its name is the one of the user.
    post_event ("posted",
                "{\"id\":\"w2\",\"channel_id\":\"general\",\"user_id\":\"bob\",\"create_at\":1700000003000,"
                "\"message\":\"hi\",\"props\":{\"from_bot\":\"true\",\"attachments\":\"none\"}}");
    post = g_ptr_array_index (general->posts, general->posts->len - 1);
    g_assert_cmpstr (post->author, ==, "robert");
    g_assert_true (post->bot);
    g_assert_null (post->attachments);
    mm_session_free (session);
}

#define THREAD(id, replies, at, unread, mentions)                                                  \
    "{\"id\":\"" id "\",\"reply_count\":" replies ",\"last_reply_at\":" at ",\"unread_replies\":" unread \
    ",\"unread_mentions\":" mentions ",\"participants\":[{\"id\":\"bob\"},{\"id\":\"eve\",\"username\":\"eva\"}]," \
    "\"post\":{\"id\":\"" id "\",\"channel_id\":\"general\",\"user_id\":\"bob\",\"create_at\":1700000000000," \
    "\"message\":\"root of " id "\"}}"
#define THREADS_PATH "/users/me/teams/core/threads"
#define THREADS_LIST THREADS_PATH "?extended=true&deleted=false&per_page=100"

static void
thread_event (const char *event, const char *data)
{
    g_autofree char *text = g_strdup_printf ("{\"event\":\"%s\",\"data\":%s,"
                                             "\"broadcast\":{\"team_id\":\"core\"}}", event, data);

    ws_notify (WS_TEXT, text, ws_data);
}

static const thread_t *
nth_thread (const mm_session_t *session, guint index)
{
    const GPtrArray *threads = mm_session_threads (session);

    g_assert_cmpuint (threads->len, >, index);
    return g_ptr_array_index ((GPtrArray *) threads, index);
}

/* The threads followed: their list, what comes to them, reading and leaving them */
static void
test_threads (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    const thread_t *thread;

    // A server with none
    mm_session_load_threads (session);
    respond ("GET", "/config/client?format=old", 200, "{\"CollapsedThreads\":\"disabled\"}");
    g_assert_null (worker->request);
    g_assert_null (mm_session_threads (session));
    g_assert_false (mm_session_follow (session, general, "t1", TRUE));
    mm_session_free (session);

    session = session_begin (dir, token);
    general = session_finish (session);
    mm_session_load_threads (session);
    respond ("GET", "/config/client?format=old", 200, "{\"CollapsedThreads\":\"default_off\"}");
    memset (events, 0, sizeof (events));
    respond ("GET", THREADS_LIST, 200,
             "{\"total\":2,\"threads\":[" THREAD ("t1", "2", "1700000001000", "0", "0") ","
             THREAD ("t2", "5", "1700000002000", "3", "1") ",{\"id\":\"bad\"},null]}");
    g_assert_null (worker->request);
    g_assert_cmpuint (events[MM_THREADS_CHANGED], ==, 1);
    thread = nth_thread (session, 0);
    g_assert_cmpuint (mm_session_threads (session)->len, ==, 2);
    g_assert_cmpstr (thread->id, ==, "t2");
    g_assert_cmpstr (thread->root->text, ==, "root of t2");
    g_assert_cmpstr (thread->root->author, ==, "robert");
    g_assert_cmpint (thread->replies, ==, 5);
    g_assert_cmpint (thread->unread, ==, 3);
    g_assert_cmpint (thread->mentions, ==, 1);
    g_assert_cmpuint (thread->people->len, ==, 2);
    g_assert_cmpstr (mm_session_person (session, "eve"), ==, "eva");

    // Read here: up to the last reply, by the clock of the server
    mm_session_read_thread (session, "t2", G_GINT64_CONSTANT (1700000002000), FALSE);
    g_assert_cmpint (nth_thread (session, 0)->unread, ==, 0);
    respond ("PUT", THREADS_PATH "/t2/read/1700000002000", 200, "{}");
    mm_session_read_thread (session, "t2", G_GINT64_CONSTANT (1700000002000), FALSE);
    g_assert_null (worker->request);

    // Refused, it is unread again and is not asked for once more until a newer reply is there.
    mm_session_load_threads (session);
    respond ("GET", THREADS_LIST, 200, "{\"threads\":[" THREAD ("t1", "2", "1700000001000", "2", "0") ","
             THREAD ("t2", "5", "1700000002000", "0", "0") "]}");
    mm_session_read_thread (session, "t1", G_GINT64_CONSTANT (1700000001000), FALSE);
    respond ("PUT", THREADS_PATH "/t1/read/1700000001000", 403, "{}");
    respond ("GET", THREADS_LIST, 200, "{\"threads\":[" THREAD ("t1", "2", "1700000001000", "2", "0") ","
             THREAD ("t2", "5", "1700000002000", "0", "0") "]}");
    g_assert_cmpint (nth_thread (session, 1)->unread, ==, 2);
    mm_session_read_thread (session, "t1", G_GINT64_CONSTANT (1700000001000), FALSE);
    g_assert_null (worker->request);

    // A reply moves its thread to the top.
    {
        g_autofree char *escaped = g_strescape (THREAD ("t1", "3", "1700000003000", "1", "0"), NULL);
        g_autofree char *data = g_strdup_printf ("{\"thread\":\"%s\"}", escaped);

        thread_event ("thread_updated", data);
    }
    thread = nth_thread (session, 0);
    g_assert_cmpstr (thread->id, ==, "t1");
    g_assert_cmpint (thread->unread, ==, 1);
    g_assert_cmpuint (mm_session_threads (session)->len, ==, 2);

    // Read on another device
    thread_event ("thread_read_changed", "{\"thread_id\":\"t1\",\"unread_replies\":0,\"unread_mentions\":0}");
    g_assert_cmpint (nth_thread (session, 0)->unread, ==, 0);
    // All of them read
    thread_event ("thread_read_changed", "{\"timestamp\":1}");
    respond ("GET", THREADS_LIST, 200, "{\"threads\":[" THREAD ("t2", "5", "1700000002000", "0", "0") ","
             THREAD ("t1", "3", "1700000003000", "0", "0") "]}");
    g_assert_cmpuint (mm_session_threads (session)->len, ==, 2);

    // Not followed any more, here and elsewhere; what the server refuses is there again.
    g_assert_true (mm_session_follow (session, general, "t1", FALSE));
    g_assert_cmpuint (mm_session_threads (session)->len, ==, 1);
    respond ("DELETE", THREADS_PATH "/t1/following", 403, "{}");
    g_assert_true (mm_session_ready (session));
    respond ("GET", THREADS_LIST, 200, "{\"threads\":[" THREAD ("t1", "3", "1700000003000", "0", "0") "]}");
    g_assert_cmpstr (nth_thread (session, 0)->id, ==, "t1");
    thread_event ("thread_follow_changed", "{\"thread_id\":\"t1\",\"state\":false}");
    g_assert_cmpuint (mm_session_threads (session)->len, ==, 0);
    // An event while the list is on its way: the list is older than it and does not undo it.
    mm_session_load_threads (session);
    thread_event ("thread_follow_changed", "{\"thread_id\":\"t1\",\"state\":false}");
    respond ("GET", THREADS_LIST, 200, "{\"threads\":[" THREAD ("t1", "3", "1700000003000", "0", "0") ","
             THREAD ("t1", "3", "1700000003000", "0", "0") "]}");
    g_assert_cmpuint (mm_session_threads (session)->len, ==, 0);
    g_assert_null (worker->request);
    // The same thread twice in it is one; an answer that is no list changes nothing.
    mm_session_load_threads (session);
    respond ("GET", THREADS_LIST, 200, "{\"threads\":[" THREAD ("t2", "5", "1700000002000", "0", "0") ","
             THREAD ("t2", "5", "1700000002000", "0", "0") "]}");
    g_assert_cmpuint (mm_session_threads (session)->len, ==, 1);
    mm_session_load_threads (session);
    respond ("GET", THREADS_LIST, 200, "{}");
    g_assert_cmpuint (mm_session_threads (session)->len, ==, 1);
    // Read up to a reply that is not the last: the answer tells what is left; never back again.
    {
        g_autofree char *escaped = g_strescape (THREAD ("t2", "6", "1700000004000", "2", "1"), NULL);
        g_autofree char *data = g_strdup_printf ("{\"thread\":\"%s\"}", escaped);

        thread_event ("thread_updated", data);
    }
    mm_session_read_thread (session, "t2", G_GINT64_CONSTANT (1700000003000), FALSE);
    g_assert_cmpint (nth_thread (session, 0)->unread, ==, 2);
    respond ("PUT", THREADS_PATH "/t2/read/1700000003000", 200, THREAD ("t2", "6", "1700000004000", "1", "0"));
    g_assert_cmpint (nth_thread (session, 0)->unread, ==, 1);
    g_assert_cmpint (nth_thread (session, 0)->mentions, ==, 0);
    mm_session_read_thread (session, "t2", G_GINT64_CONSTANT (1700000002000), TRUE);
    g_assert_null (worker->request);
    mm_session_load_threads (session);
    respond ("GET", THREADS_LIST, 200, "{\"threads\":[" THREAD ("t2", "5", "1700000002000", "0", "0") "]}");
    g_assert_cmpuint (mm_session_threads (session)->len, ==, 1);
    // Marked unread from a reply: at once, then as the server tells. It is not read while it is
    // open, and is read once it is opened again. Refused, it is as the server has it.
    {
        post_t *from = post_new (G_GINT64_CONSTANT (1700000001500), "bob", "reply");

        from->id = g_strdup ("r1");
        from->root_id = g_strdup ("t2");
        from->channel_id = g_strdup ("general");
        g_assert_true (mm_session_thread_unread (session, "t2", from));
        g_assert_cmpint (nth_thread (session, 0)->unread, ==, 1);
        mm_session_read_thread (session, "t2", G_GINT64_CONSTANT (1700000002000), FALSE);
        respond ("POST", THREADS_PATH "/t2/set_unread/r1", 200, THREAD ("t2", "5", "1700000002000", "4", "0"));
        g_assert_cmpint (nth_thread (session, 0)->unread, ==, 4);
        g_assert_null (worker->request);
        mm_session_thread_opened (session);
        mm_session_read_thread (session, "t2", G_GINT64_CONSTANT (1700000002000), FALSE);
        g_assert_cmpint (nth_thread (session, 0)->unread, ==, 0);
        respond ("PUT", THREADS_PATH "/t2/read/1700000002000", 200, "{}");
        g_assert_true (mm_session_thread_unread (session, "t2", from));
        respond ("POST", THREADS_PATH "/t2/set_unread/r1", 403, "{}");
        respond ("GET", THREADS_LIST, 200, "{\"threads\":[" THREAD ("t2", "5", "1700000002000", "0", "0") "]}");
        g_assert_cmpint (nth_thread (session, 0)->unread, ==, 0);
        g_assert_null (worker->request);
        post_free (from);
    }
    // More than a page: the next one begins after the last of it. What an event took away meanwhile
    // does not come back with the second, and what is in none of them goes.
    {
        g_autoptr (GString) page = g_string_new ("{\"threads\":[");

        for (int i = 0; i < 100; i++)
            g_string_append_printf (page, "%s{\"id\":\"x%d\",\"reply_count\":1,\"last_reply_at\":%" G_GINT64_FORMAT
                                    ",\"post\":{\"id\":\"x%d\",\"channel_id\":\"general\",\"user_id\":\"bob\","
                                    "\"create_at\":1700000000000,\"message\":\"m\"}}", i == 0 ? "" : ",", i,
                                    G_GINT64_CONSTANT (1700000009000) - i, i);
        g_string_append (page, "]}");
        mm_session_load_threads (session);
        respond ("GET", THREADS_LIST, 200, page->str);
        g_assert_cmpuint (mm_session_threads (session)->len, ==, 101);
        thread_event ("thread_follow_changed", "{\"thread_id\":\"y1\",\"state\":false}");
        respond ("GET", THREADS_LIST "&before=x99", 200, "{\"threads\":[" THREAD ("y1", "1", "1700000001000", "1", "0")
                 "," THREAD ("y2", "1", "1700000001000", "0", "0") "]}");
        g_assert_null (worker->request);
        g_assert_cmpuint (mm_session_threads (session)->len, ==, 101);
        g_assert_cmpstr (nth_thread (session, 100)->id, ==, "y2");
    }
    mm_session_load_threads (session);
    respond ("GET", THREADS_LIST, 200, "{\"threads\":[" THREAD ("t2", "5", "1700000002000", "0", "0") "]}");
    g_assert_cmpuint (mm_session_threads (session)->len, ==, 1);
    // Its first message deleted
    post_event ("post_deleted", "{\"id\":\"t2\",\"channel_id\":\"general\",\"user_id\":\"bob\","
                "\"create_at\":1700000000000,\"delete_at\":1700000009000,\"message\":\"\"}");
    g_assert_cmpuint (mm_session_threads (session)->len, ==, 0);
    g_assert_true (mm_session_follow (session, general, "t3", TRUE));
    respond ("PUT", THREADS_PATH "/t3/following", 200, "{\"status\":\"OK\"}");
    respond ("GET", THREADS_LIST, 200, "{\"threads\":null}");
    g_assert_cmpuint (mm_session_threads (session)->len, ==, 0);
    g_assert_null (worker->request);
    mm_session_free (session);
}

/* The slash commands: their list, running them, where they lead and what they say */
static void
test_commands (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    const GPtrArray *commands;
    const command_t *command;
    const post_t *post;
    const char *body;
    gsize len;

    // Asked for once
    g_assert_null (mm_session_commands (session, general));
    g_assert_null (mm_session_commands (session, general));
    respond ("GET", "/teams/core/commands/autocomplete", 403, "{}");
    g_assert_true (mm_session_ready (session));
    // Denied, they are none until the connection comes again.
    g_assert_cmpuint (mm_session_commands (session, general)->len, ==, 0);
    g_assert_null (worker->request);
    ws_reconnect ();
    relist ();
    g_assert_null (mm_session_commands (session, general));
    memset (events, 0, sizeof (events));
    respond ("GET", "/teams/core/commands/autocomplete", 200,
             "[{\"trigger\":\"poll\",\"auto_complete_desc\":\"Ask\\nall\",\"auto_complete_hint\":\"[text]\"},"
             "{\"trigger\":\"away\",\"auto_complete_desc\":\"Set your status away\"},{\"trigger\":\"settings\"},"
             "{\"trigger\":\"two words\"},{\"trigger\":\"\"},{},null]");
    g_assert_cmpuint (events[MM_COMMANDS_CAME], ==, 1);
    commands = mm_session_commands (session, general);
    g_assert_null (worker->request);
    g_assert_cmpuint (commands->len, ==, 2);
    command = g_ptr_array_index ((GPtrArray *) commands, 0);
    g_assert_cmpstr (command->trigger, ==, "away");
    command = g_ptr_array_index ((GPtrArray *) commands, 1);
    g_assert_cmpstr (command->hint, ==, "[text]");
    g_assert_null (strchr (command->about, '\n'));

    // Run in a thread; what it says is for the user alone and counts as nothing new.
    g_assert_true (mm_session_command (session, general, "/away now", "root"));
    body = g_bytes_get_data (worker->request->body, &len);
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "\"command\":\"/away now\""));
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "\"root_id\":\"root\""));
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "\"channel_id\":\"general\""));
    respond ("POST", "/commands/execute", 200, "{\"response_type\":\"ephemeral\",\"text\":\"not shown twice\"}");
    g_assert_null (worker->request);
    general->unread = 0;
    post_event ("ephemeral_message", "{\"id\":\"e1\",\"channel_id\":\"general\",\"user_id\":\"bob\","
                "\"create_at\":1700000001000,\"message\":\"You are now away\"}");
    post = g_ptr_array_index (general->posts, general->posts->len - 1);
    g_assert_cmpstr (post->text, ==, "You are now away");
    g_assert_true (post->ephemeral);
    g_assert_cmpint (general->unread, ==, 0);
    g_assert_false (mm_session_react (session, general, "e1", "+1", TRUE));
    // It is changed and taken away with the events of messages, the second with no channel, and
    // the history goes on from where it was.
    {
        const gint64 since = general->since_ms;

        post_event ("post_edited", "{\"id\":\"e1\",\"channel_id\":\"general\",\"user_id\":\"bob\",\"type\":\"system_ephemeral\","
                    "\"create_at\":1700000001000,\"update_at\":1800000000000,\"message\":\"You are back\"}");
        g_assert_cmpstr (post->text, ==, "You are back");
        g_assert_true (post->ephemeral);
        // A message of the channel with the same ID is another one.
        g_assert_false (mm_session_delete (session, general, "e1"));
        post_event ("post_deleted", "{\"id\":\"e1\",\"delete_at\":1800000000000}");
        g_assert_true (post->deleted);
        g_assert_cmpint (general->since_ms, ==, since);
    }

    // One the server does not know, and one it could not run
    g_assert_true (mm_session_command (session, general, "/nothing", NULL));
    respond ("POST", "/commands/execute", 404, "{}");
    g_assert_cmpuint (events[MM_COMMAND_FAILED], ==, 1);
    g_assert_true (mm_session_ready (session));
    g_assert_null (mm_session_refused (session)->text);

    // To a person, to a channel and to a page
    g_assert_true (mm_session_command (session, general, "/msg @bob hi", NULL));
    respond ("POST", "/commands/execute", 200, "{\"goto_location\":\"/core-team/messages/@bob\"}");
    respond ("GET", "/users/username/bob", 200, "{\"id\":\"bob\",\"username\":\"bob\"}");
    respond ("POST", "/channels/direct", 201, "{\"id\":\"direct\",\"type\":\"D\",\"name\":\"me__bob\"}");
    g_assert_cmpuint (events[MM_OPENED], ==, 1);
    g_assert_true (mm_session_command (session, general, "/join general", NULL));
    respond ("POST", "/commands/execute", 200, "{\"goto_location\":\"/core-team/channels/general\"}");
    respond ("GET", "/teams/core/channels/name/general", 200, "{\"id\":\"general\"}");
    while (worker->request != NULL)
        respond ("GET", strstr (worker->request->url, "/api/v4") + strlen ("/api/v4"), 200,
                 "{\"id\":\"general\",\"channel_id\":\"general\",\"type\":\"O\",\"name\":\"general\"}");
    g_assert_cmpuint (events[MM_OPENED], ==, 2);
    g_assert_cmpuint (events[MM_GOTO], ==, 0);
    g_assert_true (mm_session_command (session, general, "/call", NULL));
    respond ("POST", "/commands/execute", 200, "{\"goto_location\":\"https://call.example/1\"}");
    g_assert_cmpuint (events[MM_GOTO], ==, 1);
    g_assert_null (worker->request);

    // After a break there may be others.
    ws_reconnect ();
    relist ();
    g_assert_null (mm_session_commands (session, general));
    g_assert_nonnull (worker->request);
    mm_session_free (session);
}

/* The people of the team not in a channel, for a word typed after @ */
static void
test_outsiders (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    const GPtrArray *people;
    const member_t *person;

    memset (events, 0, sizeof (events));
    // No word, nothing asked
    g_assert_null (mm_session_outsiders (session, general, ""));
    g_assert_null (worker->request);
    // Asked for once while the answer is on its way, and one word at a time
    g_assert_null (mm_session_outsiders (session, general, "an"));
    g_assert_null (mm_session_outsiders (session, general, "an"));
    g_assert_null (mm_session_outsiders (session, general, "ann"));
    respond ("GET", "/users/autocomplete?team_id=core&in_channel=general&name=an", 200,
             "{\"users\":[{\"id\":\"bob\",\"username\":\"bob\"}],\"out_of_channel\":["
             "{\"id\":\"z\",\"username\":\"zoe\",\"first_name\":\"Zoe\",\"last_name\":\"Ann\"},"
             "{\"id\":\"g\",\"username\":\"gone\",\"delete_at\":5},{\"id\":\"a\",\"username\":\"anna\"}]}");
    g_assert_cmpuint (events[MM_OUTSIDERS_CAME], ==, 1);
    g_assert_null (worker->request);
    people = mm_session_outsiders (session, general, "an");
    g_assert_cmpuint (people->len, ==, 2);
    person = g_ptr_array_index ((GPtrArray *) people, 0);
    g_assert_cmpstr (person->name, ==, "anna");
    person = g_ptr_array_index ((GPtrArray *) people, 1);
    g_assert_cmpstr (person->name, ==, "zoe");
    g_assert_cmpstr (person->full_name, ==, "Zoe Ann");
    // The word typed while one is asked for waits for its answer, and is asked for after it.
    g_assert_null (mm_session_outsiders (session, general, "ann"));
    g_assert_null (mm_session_outsiders (session, general, "anna"));
    respond ("GET", "/users/autocomplete?team_id=core&in_channel=general&name=ann", 200,
             "{\"out_of_channel\":[{\"id\":\"a\",\"username\":\"anna\"}]}");
    g_assert_cmpuint (events[MM_OUTSIDERS_CAME], ==, 2);
    g_assert_null (worker->request);
    g_assert_null (mm_session_outsiders (session, general, "anna"));
    // A failure is none, and not asked for again.
    respond ("GET", "/users/autocomplete?team_id=core&in_channel=general&name=anna", 403, "{}");
    g_assert_cmpuint (events[MM_OUTSIDERS_CAME], ==, 3);
    g_assert_true (mm_session_ready (session));
    g_assert_cmpuint (mm_session_outsiders (session, general, "anna")->len, ==, 0);
    g_assert_null (worker->request);
    mm_session_free (session);
}

/* The header of a channel: changed here, and by others, as the server tells */
static void
test_header (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    const char *body;
    gsize len;

    memset (events, 0, sizeof (events));
    g_assert_null (general->header);
    g_assert_true (mm_session_set_header (session, general, "Release \"7\""));
    body = g_bytes_get_data (worker->request->body, &len);
    g_assert_cmpmem (body, len, "{\"header\":\"Release \\\"7\\\"\"}",
                     strlen ("{\"header\":\"Release \\\"7\\\"\"}"));
    respond ("PUT", "/channels/general/patch", 200,
             "{\"id\":\"general\",\"type\":\"O\",\"name\":\"general\",\"header\":\"Release \\\"7\\\"\"}");
    g_assert_cmpstr (general->header, ==, "Release \"7\"");
    g_assert_cmpuint (events[MM_CHANNELS], ==, 1);
    // Refused: the header stays, and the session goes on.
    g_assert_true (mm_session_set_header (session, general, "no"));
    respond ("PUT", "/channels/general/patch", 403, "{}");
    g_assert_cmpstr (general->header, ==, "Release \"7\"");
    g_assert_true (mm_session_ready (session));
    g_assert_nonnull (strstr (mm_session_status (session), "header"));
    // Changed by another: the channel comes as JSON in a string; empty is none.
    ws_notify (WS_TEXT, "{\"event\":\"channel_updated\",\"data\":{\"channel\":"
               "\"{\\\"id\\\":\\\"general\\\",\\\"header\\\":\\\"Freeze\\\"}\"}}", ws_data);
    g_assert_cmpstr (general->header, ==, "Freeze");
    g_assert_cmpstr (general->handle, ==, "general");
    // A new address with it
    ws_notify (WS_TEXT, "{\"event\":\"channel_updated\",\"data\":{\"channel\":"
               "\"{\\\"id\\\":\\\"general\\\",\\\"name\\\":\\\"town-square\\\",\\\"header\\\":\\\"Freeze\\\"}\"}}", ws_data);
    g_assert_cmpstr (general->handle, ==, "town-square");
    g_assert_cmpstr (general->header, ==, "Freeze");
    ws_notify (WS_TEXT, "{\"event\":\"channel_updated\",\"data\":{\"channel\":"
               "\"{\\\"id\\\":\\\"general\\\",\\\"header\\\":\\\"\\\"}\"}}", ws_data);
    g_assert_null (general->header);
    // Of a channel not in the list, and not JSON: nothing
    ws_notify (WS_TEXT, "{\"event\":\"channel_updated\",\"data\":{\"channel\":\"{\\\"id\\\":\\\"x\\\"}\"}}", ws_data);
    ws_notify (WS_TEXT, "{\"event\":\"channel_updated\",\"data\":{\"channel\":\"[\"}}", ws_data);
    g_assert_null (worker->request);
    mm_session_free (session);
}

#define SCHEDULED(id, at, message) \
    "{\"id\":\"" id "\",\"channel_id\":\"general\",\"root_id\":\"\",\"message\":\"" message "\"," \
    "\"scheduled_at\":" at ",\"update_at\":" at "}"

static const scheduled_t *
nth_scheduled (const mm_session_t *session, guint i)
{
    return g_ptr_array_index ((GPtrArray *) mm_session_scheduled (session), i);
}

/* Messages the server sends later: there only with a license, their list, kept as the server tells */
static void
test_scheduled (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    g_autoptr (GPtrArray) files = g_ptr_array_new_with_free_func (post_file_free);
    const char *body;
    gsize len;

    // A server with no license has no such key: nothing is asked.
    mm_session_load_threads (session);
    respond ("GET", "/config/client?format=old", 200, "{\"CollapsedThreads\":\"disabled\"}");
    g_assert_false (mm_session_schedules (session));
    g_assert_null (worker->request);
    g_assert_false (mm_session_schedule (session, general, "later", NULL, NULL, 1900000000000));
    mm_session_free (session);

    session = session_begin (dir, token);
    general = session_finish (session);
    mm_session_load_threads (session);
    respond ("GET", "/config/client?format=old", 200,
             "{\"CollapsedThreads\":\"disabled\",\"ScheduledPosts\":\"true\"}");
    g_assert_true (mm_session_schedules (session));
    memset (events, 0, sizeof (events));
    respond ("GET", "/posts/scheduled/team/core?includeDirectChannels=true", 200,
             "{\"core\":[" SCHEDULED ("s2", "1900000002000", "second") ",{\"id\":\"bad\"},null],"
             "\"directChannels\":[" SCHEDULED ("s1", "1900000001000", "first") "]}");
    g_assert_null (worker->request);
    g_assert_cmpuint (events[MM_SCHEDULED_CHANGED], ==, 1);
    g_assert_cmpuint (mm_session_scheduled (session)->len, ==, 2);
    g_assert_cmpstr (nth_scheduled (session, 0)->id, ==, "s1");
    g_assert_cmpstr (nth_scheduled (session, 1)->message, ==, "second");

    // Put off in a thread: the server has it once it answers.
    g_assert_true (mm_session_schedule (session, general, "in a thread", "root", NULL, 1900000003000));
    body = g_bytes_get_data (worker->request->body, &len);
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "\"scheduled_at\":1900000003000"));
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "\"root_id\":\"root\""));
    respond ("POST", "/posts/schedule", 201,
             "{\"id\":\"s3\",\"channel_id\":\"general\",\"root_id\":\"root\",\"message\":\"in a thread\","
             "\"scheduled_at\":1900000003000,\"update_at\":1}");
    g_assert_cmpuint (mm_session_scheduled (session)->len, ==, 3);
    g_assert_cmpstr (nth_scheduled (session, 2)->root_id, ==, "root");

    // Refused, its text comes back.
    memset (events, 0, sizeof (events));
    g_assert_true (mm_session_schedule (session, general, "refused", NULL, NULL, 1900000004000));
    respond ("POST", "/posts/schedule", 400, "{}");
    g_assert_cmpuint (events[MM_SCHEDULE_FAILED], ==, 1);
    g_assert_true (mm_session_ready (session));

    // With files, sent first; the message is put off after them.
    g_ptr_array_add (files, post_file_new (NULL, "a.txt", 4));
    ((post_file_t *) g_ptr_array_index (files, 0))->data = g_bytes_new_static ("text", 4);
    g_assert_true (mm_session_schedule (session, general, "with a file", NULL, files, 1900000005000));
    g_assert_null (worker->request);
    g_assert_cmpuint (general->posts->len, ==, 0);
    respond ("POST", "/files?channel_id=general&filename=a.txt", 201, "{\"file_infos\":[{\"id\":\"f1\"}]}");
    body = g_bytes_get_data (worker->request->body, &len);
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "\"file_ids\":[\"f1\"]"));
    respond ("POST", "/posts/schedule", 201,
             "{\"id\":\"s4\",\"channel_id\":\"general\",\"message\":\"with a file\",\"file_ids\":[\"f1\"],"
             "\"scheduled_at\":1900000005000,\"update_at\":1}");
    g_assert_cmpuint (mm_session_scheduled (session)->len, ==, 4);

    // Another text and time, shown at once; the files stay.
    g_assert_true (mm_session_reschedule (session, "s4", "changed", 1900000000500));
    g_assert_cmpstr (nth_scheduled (session, 0)->id, ==, "s4");
    g_assert_cmpstr (worker->request->method, ==, "PUT");
    body = g_bytes_get_data (worker->request->body, &len);
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "\"file_ids\":[\"f1\"]"));
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "\"message\":\"changed\""));
    respond ("PUT", "/posts/schedule/s4", 200,
             "{\"id\":\"s4\",\"channel_id\":\"general\",\"message\":\"changed\",\"file_ids\":[\"f1\"],"
             "\"scheduled_at\":1900000000500,\"update_at\":2}");

    // Taken away at once; sent now is a message of the channel.
    g_assert_true (mm_session_unschedule (session, "s3"));
    g_assert_cmpuint (mm_session_scheduled (session)->len, ==, 3);
    respond ("DELETE", "/posts/schedule/s3", 200, "{}");
    g_assert_true (mm_session_send_scheduled (session, "s1"));
    g_assert_cmpuint (general->posts->len, ==, 1);
    respond ("POST", "/posts", 201,
             "{\"id\":\"m\",\"channel_id\":\"general\",\"user_id\":\"me\",\"create_at\":1700000001000,"
             "\"message\":\"first\"}");
    respond ("DELETE", "/posts/schedule/s1", 200, "{}");
    g_assert_cmpuint (mm_session_scheduled (session)->len, ==, 2);
    // Not sent, it stays put off.
    g_assert_true (mm_session_send_scheduled (session, "s2"));
    respond ("POST", "/posts", 403, "{}");
    g_assert_true (mm_session_ready (session));
    g_assert_null (worker->request);
    g_assert_cmpuint (mm_session_scheduled (session)->len, ==, 2);

    // From another device; an old copy does not win.
    memset (events, 0, sizeof (events));
    ws_notify (WS_TEXT, "{\"event\":\"scheduled_post_created\",\"data\":{\"scheduledPost\":"
                        "\"{\\\"id\\\":\\\"s5\\\",\\\"channel_id\\\":\\\"general\\\",\\\"message\\\":\\\"elsewhere\\\","
                        "\\\"scheduled_at\\\":1900000009000,\\\"update_at\\\":5}\"}}", ws_data);
    g_assert_cmpuint (mm_session_scheduled (session)->len, ==, 3);
    ws_notify (WS_TEXT, "{\"event\":\"scheduled_post_updated\",\"data\":{\"scheduledPost\":"
                        "\"{\\\"id\\\":\\\"s5\\\",\\\"channel_id\\\":\\\"general\\\",\\\"message\\\":\\\"old\\\","
                        "\\\"scheduled_at\\\":1900000009000,\\\"update_at\\\":4}\"}}", ws_data);
    g_assert_cmpstr (nth_scheduled (session, 2)->message, ==, "elsewhere");
    ws_notify (WS_TEXT, "{\"event\":\"scheduled_post_updated\",\"data\":{\"scheduledPost\":"
                        "\"{\\\"id\\\":\\\"s5\\\",\\\"channel_id\\\":\\\"general\\\",\\\"message\\\":\\\"x\\\","
                        "\\\"error_code\\\":\\\"channel_archived\\\",\\\"scheduled_at\\\":1900000009000,"
                        "\\\"update_at\\\":6}\"}}", ws_data);
    g_assert_cmpstr (nth_scheduled (session, 2)->error, ==, "channel_archived");
    ws_notify (WS_TEXT, "{\"event\":\"scheduled_post_deleted\",\"data\":{\"scheduledPost\":"
                        "\"{\\\"id\\\":\\\"s5\\\",\\\"channel_id\\\":\\\"general\\\"}\"}}", ws_data);
    g_assert_cmpuint (mm_session_scheduled (session)->len, ==, 2);
    g_assert_cmpuint (events[MM_SCHEDULED_CHANGED], ==, 4);
    g_assert_null (worker->request);

    // After a break the list comes again, as the threads do: those it does not have were sent
    // meanwhile.
    ws_reconnect ();
    relist ();
    while (worker->request != NULL)
        respond (worker->request->method, strstr (worker->request->url, "/api/v4") + strlen ("/api/v4"), 200, "[]");
    mm_session_load_threads (session);
    respond ("GET", "/posts/scheduled/team/core?includeDirectChannels=true", 200,
             "{\"core\":[" SCHEDULED ("s2", "1900000002000", "second") "],\"directChannels\":[]}");
    g_assert_cmpuint (mm_session_scheduled (session)->len, ==, 1);
    mm_session_free (session);
}

static void
typing_event (const char *user, const char *root)
{
    g_autofree char *text = g_strdup_printf ("{\"event\":\"typing\",\"data\":{\"user_id\":\"%s\",\"parent_id\":\"%s\"},"
                                             "\"broadcast\":{\"channel_id\":\"general\"}}", user, root);

    ws_notify (WS_TEXT, text, ws_data);
}

static guint
typing_count (mm_session_t *session, const channel_t *channel, const char *root)
{
    g_autoptr (GPtrArray) names = mm_session_typing (session, channel, root);

    return names->len;
}

/* Who is here, the status of the user, and who is typing */
static void
test_presence (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    const char *body;
    gsize len;

    g_assert_cmpint (mm_session_person_status (session, "bob"), ==, PERSON_UNKNOWN);
    (void) mm_session_load_statuses (session, FALSE);
    body = g_bytes_get_data (worker->request->body, &len);
    g_assert_cmpmem (body, len, "[\"me\",\"bob\"]", strlen ("[\"me\",\"bob\"]"));
    memset (events, 0, sizeof (events));
    respond ("POST", "/users/status/ids", 200,
             "[{\"user_id\":\"bob\",\"status\":\"away\"},{\"user_id\":\"me\",\"status\":\"online\"},"
             "{\"user_id\":\"eve\",\"status\":\"dancing\"},{\"status\":\"away\"},null]");
    g_assert_null (worker->request);
    g_assert_cmpuint (events[MM_STATUSES_CHANGED], ==, 1);
    g_assert_cmpint (mm_session_person_status (session, "bob"), ==, PERSON_AWAY);
    g_assert_cmpint (mm_session_person_status (session, "eve"), ==, PERSON_UNKNOWN);
    g_assert_cmpint (mm_session_own_status (session), ==, PERSON_ONLINE);
    // Not again so soon; a failure stops nothing.
    (void) mm_session_load_statuses (session, FALSE);
    g_assert_null (worker->request);
    (void) mm_session_load_statuses (session, TRUE);
    respond ("POST", "/users/status/ids", 403, "{}");
    g_assert_true (mm_session_ready (session));
    g_assert_cmpint (mm_session_person_status (session, "bob"), ==, PERSON_AWAY);

    // The own one, set here and elsewhere
    g_assert_true (mm_session_set_status (session, PERSON_DND));
    body = g_bytes_get_data (worker->request->body, &len);
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "\"status\":\"dnd\""));
    respond ("PUT", "/users/me/status", 200, "{\"user_id\":\"me\",\"status\":\"dnd\"}");
    g_assert_cmpint (mm_session_own_status (session), ==, PERSON_DND);
    ws_notify (WS_TEXT, "{\"event\":\"status_change\",\"data\":{\"user_id\":\"me\",\"status\":\"offline\"}}", ws_data);
    g_assert_cmpint (mm_session_own_status (session), ==, PERSON_OFFLINE);
    // An event is newer than the answer on its way; what is asked for meanwhile is asked after it.
    (void) mm_session_load_statuses (session, TRUE);
    g_assert_false (mm_session_load_statuses (session, TRUE));
    ws_notify (WS_TEXT, "{\"event\":\"status_change\",\"data\":{\"user_id\":\"me\",\"status\":\"away\"}}", ws_data);
    respond ("POST", "/users/status/ids", 200, "[{\"user_id\":\"me\",\"status\":\"dnd\"},"
             "{\"user_id\":\"bob\",\"status\":\"ooo\"}]");
    g_assert_cmpint (mm_session_own_status (session), ==, PERSON_AWAY);
    g_assert_cmpint (mm_session_person_status (session, "bob"), ==, PERSON_AWAY);
    respond ("POST", "/users/status/ids", 200, "[]");
    g_assert_null (worker->request);
    // With the connection lost they are not known, and an answer from before it is too old.
    (void) mm_session_load_statuses (session, TRUE);
    ws_reconnect ();
    g_assert_cmpint (mm_session_own_status (session), ==, PERSON_UNKNOWN);
    g_assert_true (mm_session_load_statuses (session, FALSE));
    respond ("POST", "/users/status/ids", 200, "[{\"user_id\":\"bob\",\"status\":\"dnd\"}]");
    g_assert_cmpint (mm_session_person_status (session, "bob"), ==, PERSON_UNKNOWN);
    relist ();
    respond ("POST", "/users/status/ids", 200, "[{\"user_id\":\"bob\",\"status\":\"online\"}]");
    g_assert_cmpint (mm_session_person_status (session, "bob"), ==, PERSON_ONLINE);

    // Someone types in the channel and then in a thread of it, until the message comes.
    typing_event ("bob", "");
    typing_event ("me", "");
    g_assert_cmpuint (typing_count (session, general, NULL), ==, 1);
    g_assert_true (mm_session_anyone_typing (session));
    typing_event ("bob", "root");
    g_assert_cmpuint (typing_count (session, general, NULL), ==, 1);
    g_assert_cmpuint (typing_count (session, general, "root"), ==, 1);
    post_event ("posted", "{\"id\":\"typed\",\"channel_id\":\"general\",\"user_id\":\"bob\",\"root_id\":\"root\","
                "\"create_at\":1700000001000,\"message\":\"done\"}");
    g_assert_cmpuint (typing_count (session, general, "root"), ==, 0);
    g_assert_cmpuint (typing_count (session, general, NULL), ==, 1);
    post_event ("posted", "{\"id\":\"typed2\",\"channel_id\":\"general\",\"user_id\":\"bob\","
                "\"create_at\":1700000001500,\"message\":\"done\"}");
    g_assert_false (mm_session_anyone_typing (session));
    // A name not known is asked for.
    typing_event ("eve", "");
    typing_event ("eve", "");
    g_assert_cmpuint (typing_count (session, general, NULL), ==, 0);
    respond ("POST", "/users/ids", 200, "[{\"id\":\"eve\",\"username\":\"eva\",\"is_bot\":true}]");
    g_assert_cmpuint (typing_count (session, general, NULL), ==, 1);

    // The user types: told once in a while in each place.
    g_clear_pointer (&ws_sent, g_free);
    mm_session_send_typing (session, general, NULL);
    g_assert_nonnull (strstr (ws_sent, "\"action\":\"user_typing\""));
    g_assert_nonnull (strstr (ws_sent, "\"seq\":2"));
    g_assert_nonnull (strstr (ws_sent, "\"channel_id\":\"general\""));
    g_clear_pointer (&ws_sent, g_free);
    mm_session_send_typing (session, general, NULL);
    g_assert_null (ws_sent);
    mm_session_send_typing (session, general, "root");
    g_assert_nonnull (strstr (ws_sent, "\"parent_id\":\"root\""));
    // Sent, the message takes back what was not told yet.
    g_assert_true (mm_session_send (session, general, "text", "root"));
    g_assert_null (ws_sent);
    g_clear_pointer (&ws_sent, g_free);
    mm_session_free (session);
}

static void
test_notice (void)
{
    g_autofree char *text = g_strnfill (298, 'x');
    g_autofree char *more = g_strconcat (text, "y", (char *) NULL);
    g_autofree char *cut = g_strconcat (text, "...", (char *) NULL);
    g_autofree char *body = mm_notice_body (NULL, text);

    g_assert_cmpstr (body, ==, text);
    g_free (body);
    body = mm_notice_body (NULL, more);
    g_assert_cmpstr (body, ==, cut);
    g_free (body);
    body = mm_notice_body ("bob", "a <b>&\n\033second");
    g_assert_cmpstr (body, ==, "bob: a &lt;b&gt;&amp;\nsecond");
    g_free (body);
    body = mm_notice_body (NULL, "");
    g_assert_cmpstr (body, ==, "New message");
}

static void
test_notify (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    channel_t *direct = g_ptr_array_index ((GPtrArray *) mm_session_channels (session), 1);

    // Direct messages and mentions
    g_assert_true (mm_session_notifies (session, direct, "hi", TRUE));
    g_assert_true (mm_session_notifies (session, general, "hi", TRUE));
    g_assert_false (mm_session_notifies (session, general, "hi", FALSE));

    // To the server a direct message is always a mention.
    mm_session_set_notify_rule (session, NOTIFY_MENTIONS);
    g_assert_true (mm_session_notifies (session, general, "hi", TRUE));
    g_assert_false (mm_session_notifies (session, direct, "hi", TRUE));
    g_assert_false (mm_session_notifies (session, direct, NULL, TRUE));
    g_assert_true (mm_session_notifies (session, direct, "see, @Ivan.", TRUE));
    g_assert_true (mm_session_notifies (session, direct, "@bob @here!", TRUE));
    g_assert_false (mm_session_notifies (session, direct, "@ivanov @ivan.petrov @ivan-2 @", TRUE));

    // Only the conversations chosen
    mm_session_set_notify_rule (session, NOTIFY_NONE);
    general->notify = NOTIFY_ALL;
    g_assert_true (mm_session_notifies (session, general, "hi", FALSE));
    g_assert_false (mm_session_notifies (session, direct, "@ivan", TRUE));
    general->notify = NOTIFY_NONE;
    mm_session_set_notify_rule (session, NOTIFY_DEFAULT);
    g_assert_false (mm_session_notifies (session, general, "@ivan", TRUE));
    mm_session_free (session);
}

static void
test_rate_limit (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general;
    const channel_t *direct;
    const post_t *post;

    retry_after = "Retry-After: 1";
    respond ("POST", "/users/ids", 429, "{}");
    g_assert_null (worker->request);
    g_usleep (1100000);
    mm_session_resume (session);
    general = session_finish (session);
    direct = g_ptr_array_index ((GPtrArray *) mm_session_channels (session), 1);
    g_assert_cmpstr (direct->name, ==, "robert");

    g_assert_true (mm_session_send (session, general, "once", NULL));
    respond ("POST", "/posts", 429, "{}");
    post = g_ptr_array_index (general->posts, 0);
    g_assert_cmpint (post->delivery, ==, POST_FAILED);
    g_usleep (1100000);
    mm_session_resume (session);
    g_assert_null (worker->request);
    mm_session_free (session);
    retry_after = "Retry-After: 120";
}

static void
ws_posted (const char *id, const char *user, gint64 time_ms)
{
    g_autofree char *event = g_strdup_printf (
        "{\"event\":\"posted\",\"data\":{\"post\":\"{\\\"id\\\":\\\"%s\\\","
        "\\\"channel_id\\\":\\\"general\\\",\\\"user_id\\\":\\\"%s\\\","
        "\\\"create_at\\\":%" G_GINT64_FORMAT ",\\\"message\\\":\\\"text\\\"}\"}}",
        id, user, time_ms);

    ws_notify (WS_TEXT, event, ws_data);
}

/* Reactions of the user: shown at once, asked of the server, taken back when it refuses */
static void
test_own_reactions (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    const post_t *post;
    const char *body;
    gsize len;

    ws_posted ("r1", "bob", G_GINT64_CONSTANT (1700000001000));
    post = g_ptr_array_index (general->posts, general->posts->len - 1);
    g_assert_cmpstr (post->id, ==, "r1");
    g_assert_null (post->reactions);
    g_assert_false (mm_session_react (session, general, "nothing", "+1", TRUE));

    g_assert_true (mm_session_react (session, general, "r1", "+1", TRUE));
    g_assert_true (post_has_own_reaction (post, "+1"));
    body = g_bytes_get_data (worker->request->body, &len);
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "\"emoji_name\":\"+1\""));
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "\"user_id\":\"me\""));
    respond ("POST", "/reactions", 201, "{\"user_id\":\"me\",\"post_id\":\"r1\",\"emoji_name\":\"+1\"}");
    g_assert_cmpuint (post->reactions->len, ==, 1);
    // The same once more is nothing to ask for.
    g_assert_true (mm_session_react (session, general, "r1", "+1", TRUE));
    g_assert_null (worker->request);

    // Refused: it is there again.
    memset (events, 0, sizeof (events));
    g_assert_true (mm_session_react (session, general, "r1", "+1", FALSE));
    g_assert_null (post->reactions);
    respond ("DELETE", "/users/me/posts/r1/reactions/%2B1", 403, "{}");
    g_assert_true (post_has_own_reaction (post, "+1"));
    g_assert_cmpuint (events[MM_REACT_FAILED], ==, 1);
    g_assert_true (mm_session_ready (session));

    // What was asked for last stays, whatever comes of the one before.
    g_assert_true (mm_session_react (session, general, "r1", "eyes", TRUE));
    g_assert_true (mm_session_react (session, general, "r1", "eyes", FALSE));
    respond ("POST", "/reactions", 500, "{}");
    g_assert_false (post_has_own_reaction (post, "eyes"));
    respond ("DELETE", "/users/me/posts/r1/reactions/eyes", 200, "{\"status\":\"OK\"}");
    g_assert_false (post_has_own_reaction (post, "eyes"));
    g_assert_cmpuint (post->reactions->len, ==, 1);

    // Both refused: it was never there.
    memset (events, 0, sizeof (events));
    g_assert_true (mm_session_react (session, general, "r1", "eyes", TRUE));
    g_assert_true (mm_session_react (session, general, "r1", "eyes", FALSE));
    respond ("POST", "/reactions", 500, "{}");
    respond ("DELETE", "/users/me/posts/r1/reactions/eyes", 500, "{}");
    g_assert_false (post_has_own_reaction (post, "eyes"));
    g_assert_cmpuint (events[MM_REACT_FAILED], ==, 0);

    // What the server tells of a request does not undo the one after it, and a copy of the message
    // that has not the reaction yet does not take it away.
    g_assert_true (mm_session_react (session, general, "r1", "eyes", TRUE));
    ws_posted ("r1", "bob", G_GINT64_CONSTANT (1700000001000));
    g_assert_true (post_has_own_reaction (post, "eyes"));
    g_assert_true (mm_session_react (session, general, "r1", "eyes", FALSE));
    react_to ("r1", "reaction_added", "me", "eyes");
    g_assert_false (post_has_own_reaction (post, "eyes"));
    respond ("POST", "/reactions", 201, "{\"create_at\":1700000002000}");
    g_assert_false (post_has_own_reaction (post, "eyes"));
    // It stays if it cannot be taken away.
    respond ("DELETE", "/users/me/posts/r1/reactions/eyes", 403, "{}");
    g_assert_true (post_has_own_reaction (post, "eyes"));
    g_assert_cmpuint (events[MM_REACT_FAILED], ==, 1);
    mm_session_free (session);
}

static void
test_view (const char *dir, const char *token, const char *page)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);

    mm_session_select (session, general);
    respond ("GET", "/channels/general/posts?page=0&per_page=60", 200, page);
    g_assert_cmpint (general->unread, ==, 6);
    mm_session_select (session, NULL);
    ws_posted ("unread", "bob", G_GINT64_CONSTANT (1700000010000));
    g_assert_cmpint (general->unread, ==, 7);
    respond ("POST", "/channels/members/me/view", 200, "{}");
    g_assert_cmpint (general->unread, ==, 1);

    mm_session_select (session, general);
    mm_session_select (session, NULL);
    ws_posted ("read", "bob", G_GINT64_CONSTANT (1700000011000));
    ws_notify (WS_TEXT, "{\"event\":\"channel_viewed\",\"data\":{\"channel_id\":\"general\"}}", ws_data);
    ws_posted ("unread2", "bob", G_GINT64_CONSTANT (1700000012000));
    respond ("POST", "/channels/members/me/view", 200, "{}");
    g_assert_cmpint (general->unread, ==, 1);
    mm_session_free (session);
}

/* Marked not read from a message on: at once, as the server tells, and kept so while it is shown */
static void
test_mark_unread (const char *dir, const char *token, const char *page)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    channel_t *direct = g_ptr_array_index ((GPtrArray *) mm_session_channels (session), 1);
    const post_t *post;

    mm_session_select (session, general);
    respond ("GET", "/channels/general/posts?page=0&per_page=60", 200, page);
    respond ("POST", "/channels/members/me/view", 200, "{}");
    g_assert_cmpint (general->unread, ==, 0);
    post = g_ptr_array_index (general->posts, general->posts->len - 3);

    memset (events, 0, sizeof (events));
    g_assert_true (mm_session_mark_unread (session, general, post));
    g_assert_cmpint (general->unread, >, 0);
    g_assert_cmpint (general->viewed_ms, ==, post->time_ms - 1);
    g_assert_cmpuint (events[MM_CHANNELS], ==, 1);
    g_assert_cmpstr (worker->request->method, ==, "POST");
    g_assert_true (g_str_has_suffix (worker->request->url, "/users/me/posts/p58/set_unread"));
    g_assert_cmpuint (g_bytes_get_size (worker->request->body), ==, 2);
    respond ("POST", "/users/me/posts/p58/set_unread", 200,
             "{\"channel_id\":\"general\",\"msg_count\":14,\"mention_count\":1,\"last_viewed_at\":1700000000057}");
    g_assert_cmpint (general->unread, ==, general->total_posts - 14);
    g_assert_cmpint (general->mentions, ==, 1);
    g_assert_cmpint (general->viewed_ms, ==, G_GINT64_CONSTANT (1700000000057));

    // Shown still, it is not seen: a new message is one more not read, the focus coming back too.
    ws_posted ("new", "bob", G_GINT64_CONSTANT (1700000010000));
    g_assert_null (worker->request);
    g_assert_cmpint (general->unread, ==, general->total_posts - 14);
    mm_session_select (session, NULL);
    mm_session_select (session, general);
    g_assert_null (worker->request);
    // Another one shown, and this one again: it is seen.
    mm_session_select (session, direct);
    while (worker->request != NULL)
        respond (worker->request->method, strstr (worker->request->url, "/api/v4") + strlen ("/api/v4"), 200,
                 g_str_has_suffix (worker->request->url, "/view") ? "{}" : "[]");
    mm_session_select (session, general);
    respond ("POST", "/channels/members/me/view", 200, "{}");
    g_assert_cmpint (general->unread, ==, 0);

    // Refused, the channel shown is read again.
    g_assert_true (mm_session_mark_unread (session, general, post));
    respond ("POST", "/users/me/posts/p58/set_unread", 403, "{}");
    g_assert_true (mm_session_ready (session));
    respond ("POST", "/channels/members/me/view", 200, "{}");
    g_assert_cmpint (general->unread, ==, 0);
    ws_posted ("newer", "bob", G_GINT64_CONSTANT (1700000011000));
    respond ("POST", "/channels/members/me/view", 200, "{}");

    // Marked on another device
    ws_notify (WS_TEXT, "{\"event\":\"post_unread\",\"data\":{\"channel_id\":\"general\",\"msg_count\":10,"
               "\"mention_count\":0,\"last_viewed_at\":1700000000001}}", ws_data);
    g_assert_cmpint (general->unread, ==, general->total_posts - 10);
    g_assert_cmpint (general->viewed_ms, ==, G_GINT64_CONSTANT (1700000000001));
    g_assert_null (worker->request);
    // A message not sent yet cannot be marked.
    {
        post_t pending = *post;

        pending.delivery = POST_PENDING;
        g_assert_false (mm_session_mark_unread (session, general, &pending));
    }
    mm_session_free (session);
}

static const char *
post_id (const channel_t *channel, guint index)
{
    return ((const post_t *) g_ptr_array_index (channel->posts, index))->id;
}

static void
test_history_order (const char *dir, const char *token, const char *page)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);

    ws_posted ("old", "bob", G_GINT64_CONSTANT (1699999999990));
    ws_posted ("late", "bob", G_GINT64_CONSTANT (1700000005000));
    mm_session_select (session, general);
    respond ("GET", "/channels/general/posts?page=0&per_page=60", 200, page);
    respond ("POST", "/channels/members/me/view", 200, "{}");
    g_assert_cmpuint (general->posts->len, ==, 62);
    g_assert_cmpstr (post_id (general, 0), ==, "old");
    g_assert_cmpstr (post_id (general, 1), ==, "p1");
    g_assert_cmpstr (post_id (general, 60), ==, "p60");
    g_assert_cmpstr (post_id (general, 61), ==, "late");

    // The stray post must not hide the history between it and the loaded page.
    mm_session_older (session, general);
    respond ("GET", "/channels/general/posts?per_page=60&before=p1", 200,
             "{\"order\":[\"gap\",\"old\"],\"posts\":{"
             "\"old\":{\"id\":\"old\",\"user_id\":\"bob\",\"create_at\":1699999999990,\"message\":\"text\"},"
             "\"gap\":{\"id\":\"gap\",\"user_id\":\"bob\",\"create_at\":1699999999995,\"message\":\"gap\"}}}");
    g_assert_cmpstr (post_id (general, 0), ==, "old");
    g_assert_cmpstr (post_id (general, 1), ==, "gap");
    g_assert_cmpstr (post_id (general, 2), ==, "p1");

    // A sent post takes its place by the time of the server.
    g_assert_true (mm_session_send (session, general, "mine", NULL));
    respond ("POST", "/posts", 201,
             "{\"id\":\"mine\",\"user_id\":\"me\",\"create_at\":1700000004000,\"message\":\"mine\"}");
    g_assert_cmpstr (post_id (general, general->posts->len - 2), ==, "mine");
    g_assert_cmpstr (post_id (general, general->posts->len - 1), ==, "late");
    mm_session_free (session);
}

static void
test_reconnect (const char *dir, const char *token, const char *page)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);

    mm_session_select (session, general);
    respond ("GET", "/channels/general/posts?page=0&per_page=60", 200, page);
    respond ("POST", "/channels/members/me/view", 200, "{}");

    // Neither the response to our own post nor a thread tells what else was missed.
    ws_notify (WS_RETRYING, NULL, ws_data);
    g_assert_true (mm_session_send (session, general, "mine", NULL));
    respond ("POST", "/posts", 201,
             "{\"id\":\"mine\",\"user_id\":\"me\",\"create_at\":1700000010000,\"message\":\"mine\"}");
    mm_session_thread (session, general, "p1");
    respond ("GET", "/posts/p1/thread", 200,
             "{\"order\":[\"reply\"],\"posts\":{\"reply\":{\"id\":\"reply\",\"root_id\":\"p1\","
             "\"user_id\":\"bob\",\"create_at\":1700000009000,\"message\":\"reply\"}}}");
    ws_notify (WS_TEXT, "{\"seq_reply\":1,\"status\":\"OK\"}", ws_data);

    // A live event does not close the gap if the request for it fails.
    ws_posted ("live", "me", G_GINT64_CONSTANT (1700000020000));
    respond ("GET", "/channels/general/posts?since=1700000000999", 500, "{}");
    relist ();
    ws_reconnect ();
    respond ("GET", "/channels/general/posts?since=1700000000999", 200,
             "{\"order\":[\"missed\"],\"posts\":{\"missed\":{\"id\":\"missed\",\"user_id\":\"bob\","
             "\"create_at\":1700000021000,\"message\":\"missed\"}}}");
    relist ();

    // With the gap closed, live events move the mark again.
    ws_posted ("live2", "me", G_GINT64_CONSTANT (1700000030000));
    ws_reconnect ();
    respond ("GET", "/channels/general/posts?since=1700000030000", 200, "{\"order\":[]}");
    relist ();
    mm_session_free (session);

    // The connection drops and returns while the first page is on its way.
    session = session_begin (dir, token);
    general = session_finish (session);
    mm_session_select (session, general);
    ws_reconnect ();
    respond ("GET", "/channels/general/posts?page=0&per_page=60", 200, page);
    relist ();
    respond ("GET", "/channels/general/posts?since=1700000000999", 200, "{\"order\":[]}");
    mm_session_free (session);
}

/* The custom emoji of the server: the pages of them once the chat is there, and those added later */
static void
test_custom_emoji (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    const GPtrArray *emoji;

    respond ("POST", "/users/ids", 200, "[{\"id\":\"bob\",\"username\":\"robert\"}]");
    respond ("GET", "/users/me/teams/core/channels/members", 200, "[{\"channel_id\":\"general\",\"msg_count\":11}]");
    respond ("GET", SAVED_PATH, 200, "[]");
    // A full page asks for the next one.
    {
        g_autoptr (GString) page = g_string_new ("[");

        for (int i = 0; i < 200; i++)
            g_string_append_printf (page, "%s{\"id\":\"e%d\",\"name\":\"e%d\"}", i == 0 ? "" : ",", i, i);
        g_string_append (page, "]");
        respond ("GET", EMOJI_PATH, 200, page->str);
    }
    respond ("GET", "/emoji?page=1&per_page=200&sort=name", 200, "[{\"id\":\"p\",\"name\":\"party_parrot\"}]");
    emoji = mm_session_custom_emoji (session);
    g_assert_cmpuint (emoji->len, ==, 201);
    g_assert_cmpstr (g_ptr_array_index ((GPtrArray *) emoji, 200), ==, "party_parrot");
    ws_notify (WS_CONNECTING, NULL, ws_data);
    ws_notify (WS_TEXT, "{\"seq_reply\":1,\"status\":\"OK\"}", ws_data);
    answer_saved ();
    ws_notify (WS_TEXT, "{\"event\":\"emoji_added\",\"data\":{\"emoji\":"
               "\"{\\\"id\\\":\\\"s\\\",\\\"name\\\":\\\"shipit\\\"}\"}}", ws_data);
    g_assert_cmpuint (emoji->len, ==, 202);
    g_assert_cmpstr (g_ptr_array_index ((GPtrArray *) emoji, 201), ==, "shipit");
    mm_session_free (session);
}

/* Messages pinned and saved: at once here, back when the server refuses; their lists */
static void
test_pinned_saved (const char *dir, const char *token)
{
    static const char listed[] =
        "{\"order\":[\"p1\"],\"posts\":{\"p1\":{\"id\":\"p1\",\"channel_id\":\"general\","
        "\"user_id\":\"bob\",\"create_at\":1700000010000,\"message\":\"text\",\"is_pinned\":true}}}";
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    const GPtrArray *found;
    const post_t *post;
    const char *body;
    gsize len;
    gboolean busy;

    ws_posted ("p1", "bob", G_GINT64_CONSTANT (1700000010000));
    post = g_ptr_array_index (general->posts, general->posts->len - 1);
    g_assert_cmpstr (post->id, ==, "p1");
    g_assert_false (post->pinned);
    g_assert_false (post->saved);

    g_assert_true (mm_session_pin (session, general, post, TRUE));
    g_assert_true (post->pinned);
    // Another change waits for this one.
    g_assert_false (mm_session_pin (session, general, post, FALSE));
    respond ("POST", "/posts/p1/pin", 403, "{}");
    g_assert_false (post->pinned);
    g_assert_true (mm_session_pin (session, general, post, TRUE));
    respond ("POST", "/posts/p1/pin", 200, "{\"status\":\"OK\"}");
    g_assert_true (post->pinned);

    // Saved as a preference of the user; not any more, as told by another device
    g_assert_true (mm_session_save (session, post, TRUE));
    g_assert_true (post->saved);
    body = g_bytes_get_data (worker->request->body, &len);
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "\"flagged_post\""));
    respond ("PUT", "/users/me/preferences", 200, "{\"status\":\"OK\"}");
    g_assert_true (post->saved);
    ws_notify (WS_TEXT, "{\"event\":\"preferences_deleted\",\"data\":{\"preferences\":"
               "\"[{\\\"user_id\\\":\\\"me\\\",\\\"category\\\":\\\"flagged_post\\\","
               "\\\"name\\\":\\\"p1\\\",\\\"value\\\":\\\"true\\\"}]\"}}", ws_data);
    g_assert_false (post->saved);
    // Refused, it is not saved.
    g_assert_true (mm_session_save (session, post, TRUE));
    respond ("PUT", "/users/me/preferences", 500, "{}");
    g_assert_false (post->saved);

    // The lists, as a search finds them
    g_assert_true (mm_session_pinned (session, general));
    respond ("GET", "/channels/general/pinned", 200, listed);
    found = mm_session_found (session, &busy);
    g_assert_false (busy);
    g_assert_cmpuint (found->len, ==, 1);
    g_assert_true (mm_session_saved (session));
    respond ("GET", "/users/me/posts/flagged?per_page=60&page=0", 200, listed);
    found = mm_session_found (session, &busy);
    g_assert_cmpuint (found->len, ==, 1);
    g_assert_null (worker->request);
    mm_session_free (session);
}

/* Recent mentions: the groups first, a search of each word, and what does not mention the user goes */
static void
test_mentions (const char *dir, const char *token)
{
    static const char found[] =
        "{\"order\":[\"to\",\"own\",\"other\"],\"posts\":{"
        "\"to\":{\"id\":\"to\",\"channel_id\":\"general\",\"user_id\":\"bob\","
        "\"create_at\":1700000009000,\"message\":\"@ivan, look\"},"
        "\"own\":{\"id\":\"own\",\"channel_id\":\"general\",\"user_id\":\"me\","
        "\"create_at\":1700000008000,\"message\":\"I am @ivan\"},"
        "\"other\":{\"id\":\"other\",\"channel_id\":\"general\",\"user_id\":\"bob\","
        "\"create_at\":1700000007000,\"message\":\"@ivanov is not ivan\"}}}";
    static const char of_group[] =
        "{\"order\":[\"group\"],\"posts\":{"
        "\"group\":{\"id\":\"group\",\"channel_id\":\"general\",\"user_id\":\"bob\","
        "\"create_at\":1700000010000,\"message\":\"@devs, the build\"}}}";
    mm_session_t *session = session_begin (dir, token);
    const GPtrArray *results;
    const char *body;
    gsize len;
    gboolean busy;

    (void) session_finish (session);
    // The user again, for the words set meanwhile; no groups, as with no license: not a failure, and
    // @name is looked for, in quotes
    mm_session_mentions (session);
    results = mm_session_found (session, &busy);
    g_assert_true (busy);
    respond ("GET", "/users/me", 200, "{\"id\":\"me\",\"username\":\"ivan\"}");
    respond ("GET", "/users/me/groups", 404, "{}");
    g_assert_cmpstr (mm_session_status (session), !=, "Mattermost request failed.");
    body = g_bytes_get_data (worker->request->body, &len);
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "\"\\\"@ivan\\\"\""));
    respond ("POST", "/teams/core/posts/search", 200, found);
    results = mm_session_found (session, &busy);
    g_assert_false (busy);
    // Only the one that mentions the user, not the user's own, not @ivanov
    g_assert_cmpuint (results->len, ==, 1);
    g_assert_cmpstr (((const mm_found_t *) g_ptr_array_index ((GPtrArray *) results, 0))->post->id, ==, "to");
    g_assert_cmpuint (mm_session_search_failed (session), ==, 0);

    // A group that may be mentioned is looked for too; one that may not, not.
    mm_session_mentions (session);
    respond ("GET", "/users/me", 200, "{\"id\":\"me\",\"username\":\"ivan\"}");
    respond ("GET", "/users/me/groups", 200,
             "[{\"name\":\"devs\",\"allow_reference\":true},{\"name\":\"quiet\",\"allow_reference\":false}]");
    body = g_bytes_get_data (worker->request->body, &len);
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "@devs"));
    respond ("POST", "/teams/core/posts/search", 200, of_group);
    body = g_bytes_get_data (worker->request->body, &len);
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "@ivan"));
    respond ("POST", "/teams/core/posts/search", 200, "{\"order\":[],\"posts\":{}}");
    g_assert_null (worker->request);
    results = mm_session_found (session, &busy);
    g_assert_false (busy);
    g_assert_cmpuint (results->len, ==, 1);
    g_assert_cmpstr (((const mm_found_t *) g_ptr_array_index ((GPtrArray *) results, 0))->post->id, ==, "group");

    // A word set meanwhile is looked for; the groups not had for a failure: the search goes on, and
    // what it finds is not all.
    mm_session_mentions (session);
    respond ("GET", "/users/me", 200,
             "{\"id\":\"me\",\"username\":\"ivan\",\"notify_props\":{\"mention_keys\":\"release\"}}");
    respond ("GET", "/users/me/groups", 500, "{}");
    body = g_bytes_get_data (worker->request->body, &len);
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "release"));
    respond ("POST", "/teams/core/posts/search", 200, "{\"order\":[],\"posts\":{}}");
    respond ("POST", "/teams/core/posts/search", 200, "{\"order\":[],\"posts\":{}}");
    results = mm_session_found (session, &busy);
    g_assert_false (busy);
    g_assert_cmpuint (mm_session_search_failed (session), ==, 1);
    mm_session_free (session);
}

static void
test_search (const char *dir, const char *token)
{
    static const char found[] =
        "{\"order\":[\"new\",\"reply\",\"foreign\"],\"posts\":{"
        "\"new\":{\"id\":\"new\",\"channel_id\":\"direct\",\"user_id\":\"bob\","
        "\"create_at\":1700000009000,\"message\":\"needle\"},"
        "\"reply\":{\"id\":\"reply\",\"root_id\":\"root\",\"channel_id\":\"general\","
        "\"user_id\":\"eve\",\"create_at\":1700000001000,\"message\":\"a needle\"},"
        "\"foreign\":{\"id\":\"foreign\",\"channel_id\":\"left\",\"user_id\":\"bob\","
        "\"create_at\":1700000000000,\"message\":\"needle\"}}}";
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    const GPtrArray *results;
    const mm_found_t *first, *second;
    const char *body;
    gsize body_len;
    gboolean busy;

    mm_session_search (session, "a \"needle\"");
    body = g_bytes_get_data (worker->request->body, &body_len);
    g_assert_nonnull (g_strstr_len (body, (gssize) body_len, "\"a \\\"needle\\\"\""));
    results = mm_session_found (session, &busy);
    g_assert_true (busy);
    respond ("POST", "/teams/core/posts/search", 200, found);
    results = mm_session_found (session, &busy);
    g_assert_false (busy);
    g_assert_cmpuint (results->len, ==, 2);
    first = g_ptr_array_index ((GPtrArray *) results, 0);
    second = g_ptr_array_index ((GPtrArray *) results, 1);
    g_assert_cmpstr (first->post->id, ==, "new");
    g_assert_cmpstr (first->post->author, ==, "robert");
    g_assert_true (second->channel == general);
    g_assert_cmpstr (second->post->root_id, ==, "root");
    respond ("POST", "/users/ids", 200, "[{\"id\":\"eve\",\"username\":\"eva\"}]");
    g_assert_cmpstr (second->post->author, ==, "eva");
    // What is found is not a part of the history.
    g_assert_cmpuint (general->posts->len, ==, 0);

    // The answer to a search that another one replaced does not count.
    mm_session_search (session, "old");
    mm_session_search (session, "newer");
    respond ("POST", "/teams/core/posts/search", 200, found);
    results = mm_session_found (session, &busy);
    g_assert_true (busy);
    g_assert_cmpuint (results->len, ==, 0);

    // A server that forbids the search still serves the rest.
    respond ("POST", "/teams/core/posts/search", 403, "{}");
    results = mm_session_found (session, &busy);
    g_assert_false (busy);
    g_assert_cmpuint (results->len, ==, 0);
    mm_session_select (session, general);
    respond ("GET", "/channels/general/posts?page=0&per_page=60", 200,
             "{\"order\":[\"p\"],\"posts\":{\"p\":{\"id\":\"p\",\"user_id\":\"bob\","
             "\"create_at\":1700000002000,\"message\":\"the needles\"}}}");
    respond ("POST", "/channels/members/me/view", 200, "{}");

    // The server is asked for the beginnings of words, what is loaded for similar ones.
    mm_session_search (session, "neelde from:bob in");
    results = mm_session_found (session, &busy);
    g_assert_cmpuint (results->len, ==, 0);
    body = g_bytes_get_data (worker->request->body, &body_len);
    g_assert_nonnull (g_strstr_len (body, (gssize) body_len, "\"neelde* from:bob in\""));
    respond ("POST", "/teams/core/posts/search", 200, "{\"order\":[]}");
    mm_session_search (session, "neelde");
    respond ("POST", "/teams/core/posts/search", 200, "{\"order\":[]}");
    results = mm_session_found (session, &busy);
    g_assert_cmpuint (results->len, ==, 1);
    first = g_ptr_array_index ((GPtrArray *) results, 0);
    g_assert_true (first->channel == general);
    g_assert_cmpstr (first->post->id, ==, "p");
    mm_session_free (session);
}

static void
test_delete (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    post_t *root, *reply;

    mm_session_select (session, general);
    respond ("GET", "/channels/general/posts?page=0&per_page=60", 200,
             "{\"order\":[\"reply\",\"root\",\"bobs\"],\"posts\":{"
             "\"bobs\":{\"id\":\"bobs\",\"user_id\":\"bob\",\"create_at\":1700000000000,\"message\":\"b\"},"
             "\"root\":{\"id\":\"root\",\"user_id\":\"me\",\"create_at\":1700000001000,"
             "\"reply_count\":1,\"message\":\"r\"},"
             "\"reply\":{\"id\":\"reply\",\"root_id\":\"root\",\"user_id\":\"me\","
             "\"create_at\":1700000002000,\"message\":\"a\"}}}");
    respond ("POST", "/channels/members/me/view", 200, "{}");
    root = g_ptr_array_index (general->posts, 1);
    reply = g_ptr_array_index (general->posts, 2);

    g_assert_false (mm_session_delete (session, general, "bobs"));
    g_assert_null (worker->request);

    // Refused: the post stays, and so does the session.
    g_assert_true (mm_session_delete (session, general, "reply"));
    respond ("DELETE", "/posts/reply", 403, "{}");
    g_assert_false (reply->deleted);
    g_assert_cmpstr (mm_session_status (session), ==, "Message deletion failed.");

    g_assert_true (mm_session_delete (session, general, "reply"));
    g_assert_null (worker->request->body);
    respond ("DELETE", "/posts/reply", 200, "{\"status\":\"OK\"}");
    g_assert_true (reply->deleted);
    g_assert_false (root->deleted);
    g_assert_cmpuint (root->reply_count, ==, 0);
    g_assert_false (mm_session_delete (session, general, "reply"));

    // The event of the server tells it again.
    ws_notify (WS_TEXT, "{\"event\":\"post_deleted\",\"data\":{\"post\":\"{"
               "\\\"id\\\":\\\"reply\\\",\\\"channel_id\\\":\\\"general\\\",\\\"user_id\\\":\\\"me\\\","
               "\\\"create_at\\\":1700000002000,\\\"message\\\":\\\"a\\\"}\"}}", ws_data);
    g_assert_cmpuint (root->reply_count, ==, 0);

    // The replies go with the post that starts the thread.
    reply->deleted = FALSE;
    g_assert_true (mm_session_delete (session, general, "root"));
    respond ("DELETE", "/posts/root", 200, "{\"status\":\"OK\"}");
    g_assert_true (root->deleted);
    g_assert_true (reply->deleted);

    // A deletion is not repeated after a rate limit.
    root->deleted = FALSE;
    retry_after = "Retry-After: 1";
    g_assert_true (mm_session_delete (session, general, "root"));
    respond ("DELETE", "/posts/root", 429, "{}");
    g_usleep (1100000);
    mm_session_resume (session);
    g_assert_null (worker->request);
    retry_after = "Retry-After: 120";
    mm_session_free (session);
}

static void
test_files (const char *dir, const char *token)
{
    mm_session_t *session = session_begin (dir, token);
    channel_t *general = session_finish (session);
    g_autoptr (GPtrArray) files = g_ptr_array_new_with_free_func (post_file_free);
    g_autofree char *path = g_build_filename (dir, "got", NULL);
    g_autofree char *got = NULL;
    const post_file_t *file;
    const post_t *post;
    const char *body;
    gsize len;

    mm_session_select (session, general);
    respond ("GET", "/channels/general/posts?page=0&per_page=60", 200, "{\"order\":[]}");
    respond ("POST", "/channels/members/me/view", 200, "{}");

    // The files go first, one by one, and messages do not wait for them.
    g_ptr_array_add (files, post_file_new (NULL, "a b&c.png", 3));
    g_ptr_array_add (files, post_file_new (NULL, "two.txt", 4));
    ((post_file_t *) g_ptr_array_index (files, 0))->data = g_bytes_new_static ("\0\1\2", 3);
    ((post_file_t *) g_ptr_array_index (files, 1))->data = g_bytes_new_static ("text", 4);
    g_assert_true (mm_session_send_files (session, general, "", "root", files));
    post = g_ptr_array_index (general->posts, 0);
    g_assert_cmpint (post->delivery, ==, POST_PENDING);
    g_assert_cmpuint (post->files->len, ==, 2);
    g_assert_null (worker->request);
    body = g_bytes_get_data (worker->file->body, &len);
    g_assert_cmpmem (body, len, "\0\1\2", 3);
    g_assert_true (mm_session_send (session, general, "meanwhile", NULL));
    respond ("POST", "/posts", 201,
             "{\"id\":\"m\",\"user_id\":\"me\",\"create_at\":1700000001000,\"message\":\"meanwhile\"}");
    respond ("POST", "/files?channel_id=general&filename=a%20b%26c.png", 201,
             "{\"file_infos\":[{\"id\":\"f1\"}],\"client_ids\":[]}");
    g_assert_null (worker->request);
    respond ("POST", "/files?channel_id=general&filename=two.txt", 201,
             "{\"file_infos\":[{\"id\":\"f2\"}],\"client_ids\":[]}");
    body = g_bytes_get_data (worker->request->body, &len);
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "\"file_ids\":[\"f1\",\"f2\"]"));
    g_assert_nonnull (g_strstr_len (body, (gssize) len, "\"root_id\":\"root\""));
    respond ("POST", "/posts", 201,
             "{\"id\":\"p\",\"root_id\":\"root\",\"user_id\":\"me\",\"create_at\":1700000002000,"
             "\"message\":\"\",\"file_ids\":[\"f1\",\"f2\"],\"metadata\":{\"files\":["
             "{\"id\":\"f1\",\"name\":\"a b&c.png\",\"size\":3},"
             "{\"id\":\"f2\",\"name\":\"two.txt\",\"size\":4}]}}");
    g_assert_cmpint (post->delivery, ==, POST_DELIVERED);
    g_assert_cmpuint (post->files->len, ==, 2);
    file = g_ptr_array_index (post->files, 1);
    g_assert_cmpstr (file->id, ==, "f2");
    g_assert_cmpstr (file->name, ==, "two.txt");

    // A file that cannot be sent fails the message, not the session.
    g_assert_true (mm_session_send_files (session, general, "lost", NULL, files));
    post = g_ptr_array_index (general->posts, general->posts->len - 1);
    respond ("POST", "/files?channel_id=general&filename=a%20b%26c.png", 403, "{}");
    g_assert_cmpint (post->delivery, ==, POST_FAILED);
    g_assert_null (worker->request);
    g_assert_null (worker->file);
    g_assert_cmpstr (mm_session_status (session), ==, "File upload failed.");

    // An event without the names still shows the files.
    ws_notify (WS_TEXT, "{\"event\":\"posted\",\"data\":{\"post\":\"{"
               "\\\"id\\\":\\\"w\\\",\\\"channel_id\\\":\\\"general\\\",\\\"user_id\\\":\\\"me\\\","
               "\\\"create_at\\\":1700000003000,\\\"message\\\":\\\"\\\",\\\"file_ids\\\":[\\\"x\\\",\\\"y\\\"]}\"}}",
               ws_data);
    post = g_ptr_array_index (general->posts, 2);
    g_assert_cmpstr (post->id, ==, "w");
    g_assert_cmpuint (post->files->len, ==, 2);

    g_assert_true (mm_session_download (session, "f2", path));
    respond ("GET", "/files/f2", 404, "no");
    g_assert_false (g_file_test (path, G_FILE_TEST_EXISTS));
    g_assert_cmpuint (events[MM_FILE], ==, 0);
    g_assert_true (mm_session_download (session, "f2", path));
    g_assert_true (mm_session_download (session, "f2", path));
    respond ("GET", "/files/f2", 200, "text");
    g_assert_null (worker->file);
    g_assert_cmpuint (events[MM_FILE], ==, 1);
    g_assert_cmpstr (mm_session_downloaded (session), ==, path);
    g_assert_true (g_file_get_contents (path, &got, NULL, NULL));
    g_assert_cmpstr (got, ==, "text");
    g_assert_cmpint (g_unlink (path), ==, 0);
    mm_session_free (session);
}

int
main (void)
{
    g_autoptr (GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp ("turbomost-session-XXXXXX", &error);
    g_autofree char *token = NULL;
    g_autofree char *page = history_page ();
    mm_session_t *session;
    const GPtrArray *channels;
    const GPtrArray *trace;
    channel_t *general, *direct;
    const post_t *post;

    g_assert_no_error (error);
    token = g_build_filename (dir, "token", NULL);
    g_assert_true (http_file_write_private (token, "fixture", 7, &error));
    g_assert_no_error (error);
    session = mm_session_new ("https://mattermost.invalid", token, dir, notify, NULL, &error);
    g_assert_no_error (error);
    g_assert_nonnull (session);
    trace = mm_session_trace (session);
    g_assert_cmpuint (trace->len, ==, 1);
    post = g_ptr_array_index ((GPtrArray *) trace, 0);
    g_assert_cmpstr (post->text, ==, "GET /api/v4/users/me");

    respond ("GET", "/users/me", 200, "{\"id\":\"me\",\"username\":\"ivan\"}");
    post = g_ptr_array_index ((GPtrArray *) trace, 1);
    g_assert_cmpstr (post->text, ==, "GET /api/v4/users/me  ->  HTTP 200 (0 ms)");
    respond ("GET", "/users/me/teams", 200, "[{\"id\":\"core\",\"display_name\":\"Core Team\"}]");
    respond ("GET", "/users/me/teams/core/channels", 200,
             "[{\"id\":\"general\",\"type\":\"O\",\"name\":\"general\","
             "\"display_name\":\"General\",\"total_msg_count\":17},"
             "{\"id\":\"direct\",\"type\":\"D\",\"name\":\"me__bob\"}]");
    respond ("POST", "/users/ids", 200, "[{\"id\":\"bob\",\"username\":\"robert\"}]");
    respond ("GET", "/users/me/teams/core/channels/members", 200,
             "[{\"channel_id\":\"general\",\"msg_count\":11}]");
    // Once the chat is there: the messages the user saved
    respond ("GET", "/users/me/preferences/flagged_post", 200, "[{\"category\":\"flagged_post\",\"name\":\"p60\"}]");

    g_assert_cmpuint (events[MM_CHANNELS], ==, 1);
    g_assert_cmpstr (mm_session_status (session), ==, "WebSocket unavailable");
    ws_notify (WS_CONNECTING, NULL, ws_data);
    ws_notify (WS_TEXT, "{\"seq_reply\":1,\"status\":\"OK\"}", ws_data);
    g_assert_cmpstr (mm_session_status (session), ==, "WebSocket connected");
    channels = mm_session_channels (session);
    g_assert_cmpuint (channels->len, ==, 2);
    general = g_ptr_array_index ((GPtrArray *) channels, 0);
    direct = g_ptr_array_index ((GPtrArray *) channels, 1);
    g_assert_cmpstr (general->team, ==, "Core Team");
    g_assert_cmpstr (direct->name, ==, "robert");
    g_assert_cmpint (general->unread, ==, 6);

    mm_session_select (session, general);
    respond ("GET", "/channels/general/posts?page=0&per_page=60", 200, page);
    respond ("POST", "/channels/members/me/view", 200, "{}");
    g_assert_cmpint (general->unread, ==, 0);
    post = g_ptr_array_index (general->posts, 0);
    g_assert_cmpstr (post->id, ==, "p1");
    g_assert_cmpstr (post->author, ==, "robert");
    g_assert_cmpint (post->time_ms, ==, G_GINT64_CONSTANT (1700000000999));
    post = g_ptr_array_index (general->posts, 59);
    g_assert_cmpstr (post->id, ==, "p60");

    mm_session_older (session, general);
    respond ("GET", "/channels/general/posts?per_page=60&before=p1", 200,
             "{\"order\":[\"p0\"],\"posts\":{\"p0\":{\"id\":\"p0\",\"user_id\":\"bob\","
             "\"create_at\":1699999999999,\"message\":\"older\"}}}");
    g_assert_cmpuint (events[MM_OLDER_HISTORY], ==, 1);
    post = g_ptr_array_index (general->posts, 0);
    g_assert_cmpstr (post->id, ==, "p0");
    mm_session_older (session, general);
    g_assert_null (worker->request);

    g_assert_true (mm_session_send (session, general, "posted", NULL));
    mm_session_select (session, direct);
    g_assert_true (direct->loading);
    mm_session_select (session, NULL);
    ws_notify (WS_TEXT, "{\"event\":\"posted\",\"data\":{\"post\":\"{"
               "\\\"id\\\":\\\"new\\\",\\\"channel_id\\\":\\\"general\\\",\\\"user_id\\\":\\\"me\\\","
               "\\\"create_at\\\":1700000001000,\\\"message\\\":\\\"posted\\\"}\"}}", ws_data);
    respond ("POST", "/posts", 201,
             "{\"id\":\"new\",\"user_id\":\"me\",\"create_at\":1700000001000,\"message\":\"posted\"}");
    post = g_ptr_array_index (general->posts, general->posts->len - 1);
    g_assert_cmpstr (post->id, ==, "new");
    g_assert_cmpint (post->delivery, ==, POST_DELIVERED);
    g_assert_null (worker->request);
    g_assert_false (direct->loading);

    g_assert_cmpuint (general->posts->len, ==, 62);
    ws_notify (WS_TEXT, "{\"event\":\"post_edited\",\"data\":{\"post\":\"{"
               "\\\"id\\\":\\\"new\\\",\\\"channel_id\\\":\\\"general\\\",\\\"user_id\\\":\\\"me\\\","
               "\\\"create_at\\\":1700000001000,\\\"update_at\\\":1700000002000,"
               "\\\"message\\\":\\\"edited\\\"}\"}}", ws_data);
    g_assert_cmpstr (post->text, ==, "edited");
    ws_notify (WS_TEXT, "{\"event\":\"post_deleted\",\"data\":{\"post\":\"{"
               "\\\"id\\\":\\\"new\\\",\\\"channel_id\\\":\\\"general\\\",\\\"user_id\\\":\\\"me\\\","
               "\\\"create_at\\\":1700000001000,\\\"delete_at\\\":1700000003000,"
               "\\\"message\\\":\\\"edited\\\"}\"}}", ws_data);
    g_assert_true (post->deleted);

    ws_notify (WS_RETRYING, NULL, ws_data);
    g_assert_nonnull (strstr (mm_session_status (session), "reconnecting"));
    ws_notify (WS_TEXT, "{\"seq_reply\":1,\"status\":\"OK\"}", ws_data);
    g_autofree char *sync_path = g_strdup_printf ("/channels/general/posts?since=%" G_GINT64_FORMAT,
                                                 general->since_ms);
    respond ("GET", sync_path, 200,
             "{\"order\":[\"missed\"],\"posts\":{\"missed\":{\"id\":\"missed\",\"user_id\":\"bob\","
             "\"create_at\":1700000010000,\"message\":\"while offline\"}}}");
    relist ();
    post = g_ptr_array_index (general->posts, general->posts->len - 1);
    g_assert_cmpstr (post->id, ==, "missed");

    mm_session_thread (session, general, "missed");
    respond ("GET", "/posts/missed/thread", 200,
             "{\"order\":[\"reply\",\"missed\"],\"posts\":{"
             "\"missed\":{\"id\":\"missed\",\"user_id\":\"bob\",\"create_at\":1700000010000,"
             "\"message\":\"while offline\"},"
             "\"reply\":{\"id\":\"reply\",\"root_id\":\"missed\",\"user_id\":\"bob\","
             "\"create_at\":1700000011000,\"message\":\"in thread\"}}}");
    post = g_ptr_array_index (general->posts, general->posts->len - 1);
    g_assert_cmpstr (post->root_id, ==, "missed");
    g_assert_true (mm_session_send (session, general, "thread reply", "missed"));
    gsize body_len;
    const char *body = g_bytes_get_data (worker->request->body, &body_len);
    g_assert_nonnull (g_strstr_len (body, (gssize) body_len, "\"root_id\":\"missed\""));
    respond ("POST", "/posts", 201,
             "{\"id\":\"thread-reply\",\"root_id\":\"missed\",\"user_id\":\"me\","
             "\"create_at\":1700000012000,\"update_at\":1700000019000,\"message\":\"thread reply\"}");
    post = g_ptr_array_index (general->posts, general->posts->len - 1);
    g_assert_cmpstr (post->root_id, ==, "missed");
    g_assert_cmpint (post->delivery, ==, POST_DELIVERED);

    g_assert_false (mm_session_edit (session, general, "missed", "someone else's post"));
    g_assert_null (worker->request);
    g_assert_true (mm_session_edit (session, general, "thread-reply", "fixed reply"));
    body = g_bytes_get_data (worker->request->body, &body_len);
    g_assert_cmpmem (body, body_len, "{\"message\":\"fixed reply\"}", strlen ("{\"message\":\"fixed reply\"}"));
    respond ("PUT", "/posts/thread-reply/patch", 200,
             "{\"id\":\"thread-reply\",\"root_id\":\"missed\",\"user_id\":\"me\","
             "\"create_at\":1700000012000,\"edit_at\":1700000013000,\"update_at\":1700000013000,"
             "\"message\":\"fixed reply\"}");
    g_assert_cmpstr (post->text, ==, "fixed reply");
    g_assert_cmpuint (events[MM_EDITED], ==, 1);
    ws_notify (WS_TEXT, "{\"event\":\"posted\",\"data\":{\"post\":\"{"
               "\\\"id\\\":\\\"thread-reply\\\",\\\"root_id\\\":\\\"missed\\\","
               "\\\"channel_id\\\":\\\"general\\\",\\\"user_id\\\":\\\"me\\\","
               "\\\"create_at\\\":1700000012000,\\\"update_at\\\":1700000019000,"
               "\\\"message\\\":\\\"thread reply\\\"}\"}}", ws_data);
    g_assert_cmpstr (post->text, ==, "fixed reply");
    g_assert_true (mm_session_edit (session, general, "thread-reply", "second change"));
    respond ("PUT", "/posts/thread-reply/patch", 400, "{}");
    g_assert_cmpstr (post->text, ==, "fixed reply");
    g_assert_cmpuint (events[MM_EDIT_FAILED], ==, 1);

    g_assert_true (mm_session_edit (session, general, "thread-reply", "second change"));
    ws_notify (WS_TEXT, "{\"event\":\"post_edited\",\"data\":{\"post\":\"{"
               "\\\"id\\\":\\\"thread-reply\\\",\\\"root_id\\\":\\\"missed\\\","
               "\\\"channel_id\\\":\\\"general\\\",\\\"user_id\\\":\\\"me\\\","
               "\\\"create_at\\\":1700000012000,\\\"edit_at\\\":1700000015000,"
               "\\\"update_at\\\":1700000015000,\\\"message\\\":\\\"newer edit\\\"}\"}}", ws_data);
    respond ("PUT", "/posts/thread-reply/patch", 200,
             "{\"id\":\"thread-reply\",\"root_id\":\"missed\",\"user_id\":\"me\","
             "\"create_at\":1700000012000,\"edit_at\":1700000014000,\"update_at\":1700000014000,"
             "\"message\":\"second change\"}");
    g_assert_cmpstr (post->text, ==, "newer edit");
    g_assert_cmpuint (events[MM_EDITED], ==, 2);

    g_assert_true (mm_session_edit (session, general, "thread-reply", "same timestamp"));
    respond ("PUT", "/posts/thread-reply/patch", 200,
             "{\"id\":\"thread-reply\",\"root_id\":\"missed\",\"user_id\":\"me\","
             "\"create_at\":1700000012000,\"edit_at\":1700000015000,\"update_at\":1700000015000,"
             "\"message\":\"same timestamp\"}");
    g_assert_cmpstr (post->text, ==, "same timestamp");

    g_assert_true (mm_session_send (session, general, "keep this draft", NULL));
    respond ("POST", "/posts", 401, "{}");
    post = g_ptr_array_index ((GPtrArray *) trace, trace->len - 1);
    g_assert_cmpstr (post->text, ==, "POST /api/v4/posts  ->  HTTP 401 (0 ms)");
    post = g_ptr_array_index (general->posts, general->posts->len - 1);
    g_assert_cmpstr (post->text, ==, "keep this draft");
    g_assert_cmpint (post->delivery, ==, POST_FAILED);
    g_assert_nonnull (strstr (mm_session_status (session), "expired"));
    mm_session_select (session, direct);
    g_assert_null (worker->request);
    g_assert_false (mm_session_send (session, general, "do not retry", NULL));
    mm_session_free (session);

    session = mm_session_new ("https://mattermost.invalid", token, dir, notify, NULL, &error);
    g_assert_no_error (error);
    respond ("GET", "/users/me", 429, "{}");
    g_assert_nonnull (strstr (mm_session_status (session), "Rate limited"));
    mm_session_resume (session);
    g_assert_null (worker->request);
    mm_session_free (session);

    test_rate_limit (dir, token);
    test_view (dir, token, page);
    test_mark_unread (dir, token, page);
    test_history_order (dir, token, page);
    test_reconnect (dir, token, page);
    test_search (dir, token);
    test_mentions (dir, token);
    test_pinned_saved (dir, token);
    test_custom_emoji (dir, token);
    test_delete (dir, token);
    test_files (dir, token);
    test_membership (dir, token);
    test_members (dir, token);
    test_last_post (dir, token);
    test_quotes_reactions (dir, token);
    test_own_reactions (dir, token);
    test_attachments (dir, token);
    test_threads (dir, token);
    test_commands (dir, token);
    test_outsiders (dir, token);
    test_header (dir, token);
    test_scheduled (dir, token);
    test_presence (dir, token);
    test_locate (dir, token);
    test_unseen (dir, token);
    test_notify (dir, token);
    test_notice ();

    g_assert_cmpint (g_unlink (token), ==, 0);
    g_assert_cmpint (g_rmdir (dir), ==, 0);
    return 0;
}

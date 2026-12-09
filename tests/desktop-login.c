/* Exercise the Desktop SSO callback and token exchange without touching a live server. */

#include <config.h>
#undef G_DISABLE_ASSERT

#include <gio/gio.h>
#include <string.h>

#include "src/desktop-login.h"
#include "src/mm/api.h"
#include "src/mm/json.h"

static void
exercise_password_request (void)
{
    g_autofree char *body = mm_json_password_body ("fixture", " pass\"word ", "012345");
    g_autoptr (GError) error = NULL;
    JsonParser *parser = json_parser_new ();
    JsonObject *object;
    http_request_t *request =
        mm_api_password_request ("https://mattermost.invalid/", body, &error);

    g_assert_no_error (error);
    g_assert_nonnull (request);
    g_assert_cmpstr (request->url, ==, "https://mattermost.invalid/api/v4/users/login");
    g_assert_cmpstr (request->method, ==, "POST");
    g_assert_false (request->follow);
    g_assert_cmpuint (request->headers->len, ==, 2);
    g_assert_true (json_parser_load_from_data (parser, g_bytes_get_data (request->body, NULL),
                                              (gssize) g_bytes_get_size (request->body), &error));
    g_assert_no_error (error);
    object = json_node_get_object (json_parser_get_root (parser));
    g_assert_cmpstr (mm_json_string (object, "login_id"), ==, "fixture");
    g_assert_true (g_str_equal (mm_json_string (object, "password"), " pass\"word "));
    g_assert_true (g_str_equal (mm_json_string (object, "token"), "012345"));
    g_object_unref (parser);
    http_request_free (request);
}

int
main (void)
{
    const char *host = "https://mattermost.invalid/mm/";
    const char *uri = "mattermost-dev://mattermost.invalid/mm/login/desktop?"
        "client_token=dev-expected&server_token=fixture-token&isDesktopDev=true";
    g_autoptr (GFile) file = g_file_new_for_uri (uri);
    g_autofree char *delivered = g_file_get_uri (file);
    g_autofree char *token = desktop_callback_token (host, "dev-expected", delivered);
    g_autoptr (GError) error = NULL;
    const char *header = "Token: fixture-session\r\n";
    http_request_t *request;
    http_response_t *response;

    g_assert_true (g_strcmp0 (token, "fixture-token") == 0);
    g_clear_pointer (&token, g_free);
    token = desktop_callback_token (host, "dev-expected",
                                    "https://mattermost.invalid/mm/login/desktop?"
                                    "client_token=dev-expected&server_token=from-browser");
    g_assert_cmpstr (token, ==, "from-browser");
    g_assert_null (desktop_callback_token (host, "dev-other", delivered));
    g_assert_null (desktop_callback_token ("https://other.invalid/mm/", "dev-expected", uri));
    g_assert_null (desktop_callback_token ("https://mattermost.invalid", "dev-expected", uri));
    g_assert_null (desktop_callback_token (host, "dev-expected",
                    "mattermost-dev://mattermost.invalid/mm/login/desktop?"
                    "client_token=dev-expected&server_token=x&server_token=y"));
    g_assert_null (desktop_callback_token (host, "dev-expected",
                    "mattermost-dev://mattermost.invalid/mm/login/desktop?"
                    "client_token=dev-expected&server_token=%0aInjected"));
    g_assert_null (desktop_callback_token (host, "dev-expected",
                    "mattermost-dev://mattermost.invalid/mm/login/desktop/other?"
                    "client_token=dev-expected&server_token=x"));

    request = mm_api_desktop_request (host, "{\"token\":\"fixture-token\"}", &error);
    g_assert_no_error (error);
    g_assert_nonnull (request);
    g_assert_cmpstr (request->url, ==, "https://mattermost.invalid/mm/api/v4/users/login/desktop_token");
    g_assert_cmpstr (request->method, ==, "POST");
    g_assert_false (request->follow);
    g_assert_cmpuint (request->headers->len, ==, 2);
    http_request_free (request);

    response = http_response_new (NULL);
    response->state = HTTP_STATE_COMPLETE;
    response->status = 200;
    http_response_header_line (response, header, strlen (header));
    g_assert_true (g_strcmp0 (mm_api_session_token (response), "fixture-session") == 0);
    response->status = 201;
    g_assert_true (g_strcmp0 (mm_api_session_token (response), "fixture-session") == 0);
    response->status = 401;
    g_assert_null (mm_api_session_token (response));
    http_response_free (response);
    exercise_password_request ();
    return 0;
}

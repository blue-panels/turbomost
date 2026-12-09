/* Exercise request construction without opening any network sockets. */

#include <config.h>

#undef G_DISABLE_ASSERT
#include <glib/gstdio.h>

#include "src/mm/api.h"
#include "src/net/http-file.h"

int
main (void)
{
    static const char fixture_token[] = "fixture-token\n";
    GError *error = NULL;
    g_autofree char *dir = g_dir_make_tmp ("turbomost-request-XXXXXX", &error);
    g_autofree char *token_file = NULL;
    http_request_t *request;
    const http_header_t *auth;

    g_assert_no_error (error);
    token_file = g_build_filename (dir, "token", NULL);
    g_assert_true (http_file_write_private (token_file, fixture_token, sizeof (fixture_token) - 1,
                                           &error));
    g_assert_no_error (error);

    request = mm_api_request_new ("https://mattermost.invalid/mattermost/", token_file, "GET",
                                  "/users/me", NULL, &error);
    g_assert_no_error (error);
    g_assert_nonnull (request);
    g_assert_cmpstr (request->url, ==, "https://mattermost.invalid/mattermost/api/v4/users/me");
    g_assert_cmpint (request->connect_timeout_ms, ==, 10000);
    g_assert_false (request->follow);
    auth = g_ptr_array_index (request->headers, 0);
    g_assert_cmpstr (auth->name, ==, "Authorization");
    g_assert_true (g_str_equal (auth->value, "Bearer fixture-token"));
    http_request_free (request);

    request = mm_api_request_new ("http://127.0.0.1", token_file, "GET", "/users/me", NULL, &error);
    g_assert_null (request);
    g_assert_error (error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE);
    g_clear_error (&error);

    g_assert_cmpint (g_chmod (token_file, 0644), ==, 0);
    request = mm_api_request_new ("https://mattermost.invalid", token_file, "GET", "/users/me", NULL,
                                  &error);
    g_assert_null (request);
    g_assert_error (error, G_FILE_ERROR, G_FILE_ERROR_PERM);
    g_clear_error (&error);

    g_assert_cmpint (g_unlink (token_file), ==, 0);
    g_assert_cmpint (g_rmdir (dir), ==, 0);
    return 0;
}

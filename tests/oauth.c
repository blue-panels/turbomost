/* Exercise OAuth request configuration and loopback callback validation offline. */

#include <config.h>
#undef G_DISABLE_ASSERT

#include "src/mm-api.h"
#include "src/oauth.h"

int
main (void)
{
    g_autofree char *challenge = oauth_challenge ("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk");
    g_autofree char *code = NULL;
    g_autoptr (GError) error = NULL;
    http_request_t *request;
    const http_header_t *header;
    gboolean denied;

    g_assert_cmpstr (challenge, ==, "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM");

    code = oauth_callback_code ("GET /callback?code=fixture%2Bcode&state=expected HTTP/1.1\r\n",
                                "expected", &denied);
    g_assert_true (g_strcmp0 (code, "fixture+code") == 0);
    g_assert_false (denied);
    g_clear_pointer (&code, g_free);

    code = oauth_callback_code ("GET /callback?code=x&state=unexpected HTTP/1.1\r\n",
                                "expected", &denied);
    g_assert_null (code);
    g_assert_false (denied);
    code = oauth_callback_code ("GET /callback?code=a&code=b&state=expected HTTP/1.1\r\n",
                                "expected", &denied);
    g_assert_null (code);
    code = oauth_callback_code ("GET /other?code=a&state=expected HTTP/1.1\r\n",
                                "expected", &denied);
    g_assert_null (code);
    code = oauth_callback_code ("GET /callback?error=access_denied&state=expected HTTP/1.1\r\n",
                                "expected", &denied);
    g_assert_null (code);
    g_assert_true (denied);

    request = mm_api_oauth_request ("https://mattermost.invalid/mm/",
                                   "grant_type=authorization_code", &error);
    g_assert_no_error (error);
    g_assert_nonnull (request);
    g_assert_cmpstr (request->url, ==, "https://mattermost.invalid/mm/oauth/access_token");
    g_assert_cmpstr (request->method, ==, "POST");
    g_assert_false (request->follow);
    g_assert_cmpuint (request->headers->len, ==, 2);
    header = g_ptr_array_index (request->headers, 1);
    g_assert_cmpstr (header->name, ==, "Content-Type");
    g_assert_cmpstr (header->value, ==, "application/x-www-form-urlencoded");
    http_request_free (request);

    request = mm_api_oauth_request ("http://127.0.0.1", "grant_type=authorization_code", &error);
    g_assert_null (request);
    g_assert_error (error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE);
    return 0;
}

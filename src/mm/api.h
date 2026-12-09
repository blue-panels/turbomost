/* turbomost: Mattermost REST requests. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_MM_API_H
#define TURBOMOST_MM_API_H

#include "src/net/http-request.h"

gboolean mm_api_host_valid (const char *host);
gboolean mm_api_token_valid (const char *token);
char *mm_api_read_token (const char *token_file, GError **error);

/* Build a request for the configured HTTPS server using its private token file. */
http_request_t *mm_api_request_new (const char *host, const char *token_file, const char *method,
                                    const char *path, const char *json, GError **error);

/* Send a file, or with no data get one. It may take minutes. */
http_request_t *mm_api_file_request (const char *host, const char *token_file, const char *path,
                                     GBytes *data, GError **error);
http_request_t *mm_api_oauth_request (const char *host, const char *form, GError **error);
http_request_t *mm_api_desktop_request (const char *host, const char *json, GError **error);
http_request_t *mm_api_password_request (const char *host, const char *json, GError **error);
const char *mm_api_session_token (const http_response_t *response);
char *mm_api_response_summary (const http_response_t *response);

#endif

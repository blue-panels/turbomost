/* turbomost: JSON payloads from the Mattermost REST API. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_MM_JSON_H
#define TURBOMOST_MM_JSON_H

#include <json-glib/json-glib.h>

#include "model.h"
#include "net/http-request.h"

JsonParser *mm_json_response (const http_response_t *response, GError **error);
const char *mm_json_string (JsonObject *object, const char *member);
gint64 mm_json_integer (JsonObject *object, const char *member);
GPtrArray *mm_json_posts (JsonNode *root, GError **error);
GPtrArray *mm_json_channels (JsonNode *root, GError **error);
post_t *mm_json_post (JsonObject *object);
char *mm_json_post_body (const char *channel_id, const char *message, const char *pending_id,
                         const char *root_id, const GPtrArray *file_ids);
char *mm_json_uploaded_id (JsonObject *object);
char *mm_json_edit_body (const char *message);
char *mm_json_view_body (const char *channel_id);
char *mm_json_search_body (const char *terms);

char *mm_json_password_body (const char *id, const char *password, const char *mfa);

char *mm_json_ws_challenge (const char *token);

#endif

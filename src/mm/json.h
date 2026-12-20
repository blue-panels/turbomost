/* turbomost: JSON payloads from the Mattermost REST API. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_MM_JSON_H
#define TURBOMOST_MM_JSON_H

#include <json-glib/json-glib.h>

#include "src/model.h"
#include "src/net/http-request.h"

JsonParser *mm_json_response (const http_response_t *response, GError **error);
const char *mm_json_string (JsonObject *object, const char *member);
/* The array that is @member, NULL for none */
JsonArray *mm_json_array (JsonObject *object, const char *member);
gint64 mm_json_integer (JsonObject *object, const char *member);
GPtrArray *mm_json_posts (JsonNode *root, GError **error);
GPtrArray *mm_json_channels (JsonNode *root, GError **error);
/* NULL if it is not a channel */
channel_t *mm_json_channel (JsonObject *object);
post_t *mm_json_post (JsonObject *object);
char *mm_json_post_body (const char *channel_id, const char *message, const char *pending_id,
                         const char *root_id, const GPtrArray *file_ids);
char *mm_json_uploaded_id (JsonObject *object);
char *mm_json_edit_body (const char *message);
char *mm_json_header_body (const char *header);
char *mm_json_channel_header (JsonObject *object);
char *mm_json_command_body (const char *channel_id, const char *team_id, const char *root_id, const char *command);
char *mm_json_ids_body (const GPtrArray *ids);
char *mm_json_status_body (const char *user_id, const char *status);
char *mm_json_ws_typing (gint64 seq, const char *channel_id, const char *root_id);
char *mm_json_reaction_body (const char *user_id, const char *post_id, const char *name);
char *mm_json_view_body (const char *channel_id);
char *mm_json_search_body (const char *terms);
/* A page of a search, @per_page at a time from the newest */
char *mm_json_search_page_body (const char *terms, int page, int per_page);
/* The preference that saves a message, as a list of one */
char *mm_json_saved_body (const char *me, const char *post_id);
char *mm_json_term_body (const char *term);
char *mm_json_member_body (const char *user_id);
char *mm_json_direct_body (const char *user_id, const char *other_id);
char *mm_json_channel_body (const char *team_id, const char *handle, const char *name,
                            gboolean private_channel);

char *mm_json_password_body (const char *id, const char *password, const char *mfa);

char *mm_json_ws_challenge (const char *token);

#endif

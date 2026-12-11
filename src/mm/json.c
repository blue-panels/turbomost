/* turbomost: JSON payloads from the Mattermost REST API. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/mm/json.h"

/* --------------------------------------------------------------------------------------------- */

JsonParser *
mm_json_response (const http_response_t *response, GError **error)
{
    JsonParser *parser;
    g_autofree char *data = NULL;
    gssize len;

    if (response->state != HTTP_STATE_COMPLETE)
    {
        g_set_error_literal (error, G_IO_CHANNEL_ERROR, G_IO_CHANNEL_ERROR_FAILED,
                             "Mattermost request failed");
        return NULL;
    }

    if (response->status < 200 || response->status >= 300)
    {
        const char *message;

        switch (response->status)
        {
        case 401:
            message = "Mattermost session expired. Replace the token and restart.";
            break;
        case 403:
            message = "Mattermost denied access. Check permissions and restart.";
            break;
        case 429:
            message = "Mattermost rate limit reached.";
            break;
        default:
            message = "Mattermost returned an unexpected HTTP status.";
            break;
        }
        g_set_error_literal (error, G_IO_CHANNEL_ERROR, G_IO_CHANNEL_ERROR_FAILED, message);
        return NULL;
    }

    data = g_malloc (response->body->size + 1);
    len = http_body_read (response->body, 0, data, response->body->size, error);
    if (len < 0)
        return NULL;

    parser = json_parser_new ();
    if ((gsize) len != response->body->size
        || !json_parser_load_from_data (parser, data, len, NULL)
        || json_parser_get_root (parser) == NULL)
    {
        // The response may contain private text. Report the failure without quoting it.
        g_set_error_literal (error, G_IO_CHANNEL_ERROR, G_IO_CHANNEL_ERROR_FAILED,
                             "Invalid JSON in Mattermost response");
        g_object_unref (parser);
        return NULL;
    }
    return parser;
}

/* --------------------------------------------------------------------------------------------- */

const char *
mm_json_string (JsonObject *object, const char *member)
{
    JsonNode *node = json_object_get_member (object, member);

    return node != NULL && json_node_get_value_type (node) == G_TYPE_STRING
        ? json_node_get_string (node) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

gint64
mm_json_integer (JsonObject *object, const char *member)
{
    JsonNode *node = json_object_get_member (object, member);

    return node != NULL && json_node_get_value_type (node) == G_TYPE_INT64
        ? json_node_get_int (node) : 0;
}

/* --------------------------------------------------------------------------------------------- */

static JsonArray *
mm_json_array (JsonObject *object, const char *member)
{
    JsonNode *node = json_object_get_member (object, member);

    return node != NULL && JSON_NODE_HOLDS_ARRAY (node) ? json_node_get_array (node) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

static GPtrArray *
mm_json_post_files (JsonObject *object)
{
    JsonNode *metadata = json_object_get_member (object, "metadata");
    JsonArray *infos = metadata != NULL && JSON_NODE_HOLDS_OBJECT (metadata)
        ? mm_json_array (json_node_get_object (metadata), "files") : NULL;
    JsonArray *ids = mm_json_array (object, "file_ids");
    GPtrArray *files = g_ptr_array_new_with_free_func (post_file_free);

    for (guint i = 0; infos != NULL && i < json_array_get_length (infos); i++)
    {
        JsonNode *node = json_array_get_element (infos, i);
        JsonObject *info = JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
        const char *id = info != NULL ? mm_json_string (info, "id") : NULL;
        const char *name = info != NULL ? mm_json_string (info, "name") : NULL;

        if (id != NULL && *id != '\0')
            g_ptr_array_add (files, post_file_new (id, name != NULL && *name != '\0' ? name : "file",
                                                   MAX (0, mm_json_integer (info, "size"))));
    }
    // An event may come without the names.
    if (files->len != 0)
        ids = NULL;
    for (guint i = 0; ids != NULL && i < json_array_get_length (ids); i++)
    {
        JsonNode *node = json_array_get_element (ids, i);

        if (json_node_get_value_type (node) == G_TYPE_STRING)
            g_ptr_array_add (files, post_file_new (json_node_get_string (node), "file", 0));
    }
    if (files->len == 0)
        g_clear_pointer (&files, g_ptr_array_unref);
    return files;
}

/* --------------------------------------------------------------------------------------------- */

static JsonObject *
mm_json_object (JsonObject *object, const char *member)
{
    JsonNode *node = object != NULL ? json_object_get_member (object, member) : NULL;

    return node != NULL && JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* The message a link in this one shows, as Mattermost embeds it */
static post_quote_t *
mm_json_post_quote (JsonObject *metadata)
{
    JsonArray *embeds = metadata != NULL ? mm_json_array (metadata, "embeds") : NULL;

    for (guint i = 0; embeds != NULL && i < json_array_get_length (embeds); i++)
    {
        JsonNode *node = json_array_get_element (embeds, i);
        JsonObject *embed = JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
        JsonObject *data = mm_json_object (embed, "data");
        JsonObject *post = mm_json_object (data, "post");
        const char *user_id = post != NULL ? mm_json_string (post, "user_id") : NULL;
        const char *message = post != NULL ? mm_json_string (post, "message") : NULL;
        const char *channel = data != NULL ? mm_json_string (data, "channel_display_name") : NULL;
        post_quote_t *quote;

        if (embed == NULL || g_strcmp0 (mm_json_string (embed, "type"), "permalink") != 0
            || user_id == NULL || *user_id == '\0' || message == NULL)
            continue;
        quote = g_new0 (post_quote_t, 1);
        quote->user_id = g_strdup (user_id);
        quote->author = g_strdup (user_id);
        quote->time_ms = mm_json_integer (post, "create_at");
        quote->text = g_strdup (message);
        quote->channel = channel != NULL && *channel != '\0' ? model_label (channel) : NULL;
        return quote;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

static GPtrArray *
mm_json_post_reactions (JsonObject *metadata)
{
    JsonArray *array = metadata != NULL ? mm_json_array (metadata, "reactions") : NULL;
    GPtrArray *reactions = NULL;

    for (guint i = 0; array != NULL && i < json_array_get_length (array); i++)
    {
        JsonNode *node = json_array_get_element (array, i);
        JsonObject *object = JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
        const char *name = object != NULL ? mm_json_string (object, "emoji_name") : NULL;
        const char *user_id = object != NULL ? mm_json_string (object, "user_id") : NULL;

        if (name == NULL || *name == '\0' || user_id == NULL || *user_id == '\0')
            continue;
        if (reactions == NULL)
            reactions = g_ptr_array_new_with_free_func (post_reaction_free);
        g_ptr_array_add (reactions, post_reaction_new (name, user_id));
    }
    return reactions;
}

/* --------------------------------------------------------------------------------------------- */

post_t *
mm_json_post (JsonObject *object)
{
    const char *id = mm_json_string (object, "id");
    const char *user_id = mm_json_string (object, "user_id");
    const char *message = mm_json_string (object, "message");
    const char *root_id = mm_json_string (object, "root_id");
    const gint64 created = mm_json_integer (object, "create_at");
    post_t *post;

    if (id == NULL || *id == '\0' || user_id == NULL || *user_id == '\0'
        || message == NULL || created <= 0 || created >= G_GINT64_CONSTANT (253402300800000))
        return NULL;

    post = post_new (created, user_id, message);
    post->id = g_strdup (id);
    post->user_id = g_strdup (user_id);
    post->channel_id = g_strdup (mm_json_string (object, "channel_id"));
    if (root_id != NULL && *root_id != '\0')
        post->root_id = g_strdup (root_id);
    post->reply_count = (guint) CLAMP (mm_json_integer (object, "reply_count"), 0, G_MAXUINT);
    post->pending_id = g_strdup (mm_json_string (object, "pending_post_id"));
    const gint64 deleted = mm_json_integer (object, "delete_at");

    post->edit_ms = mm_json_integer (object, "edit_at");
    post->update_ms = MAX (MAX (created, deleted), MAX (post->edit_ms, mm_json_integer (object, "update_at")));
    post->deleted = deleted > 0;
    post->files = mm_json_post_files (object);
    post->quote = mm_json_post_quote (mm_json_object (object, "metadata"));
    post->reactions = mm_json_post_reactions (mm_json_object (object, "metadata"));
    return post;
}

/* --------------------------------------------------------------------------------------------- */

GPtrArray *
mm_json_posts (JsonNode *root, GError **error)
{
    JsonObject *object, *posts;
    JsonArray *order;
    JsonNode *node;
    GPtrArray *list;
    guint i;

    if (root == NULL || !JSON_NODE_HOLDS_OBJECT (root))
        goto invalid;

    object = json_node_get_object (root);
    node = json_object_get_member (object, "order");
    if (node == NULL || (!JSON_NODE_HOLDS_ARRAY (node) && !JSON_NODE_HOLDS_NULL (node)))
        goto invalid;
    order = JSON_NODE_HOLDS_ARRAY (node) ? json_node_get_array (node) : NULL;
    list = g_ptr_array_new_with_free_func (post_free);
    if (order == NULL || json_array_get_length (order) == 0)
        return list;

    node = json_object_get_member (object, "posts");
    if (node == NULL || !JSON_NODE_HOLDS_OBJECT (node))
    {
        g_ptr_array_unref (list);
        goto invalid;
    }
    posts = json_node_get_object (node);

    for (i = json_array_get_length (order); i > 0; i--)
    {
        const char *id;
        post_t *post = NULL;

        node = json_array_get_element (order, i - 1);
        id = json_node_get_value_type (node) == G_TYPE_STRING ? json_node_get_string (node) : NULL;
        node = id != NULL ? json_object_get_member (posts, id) : NULL;
        if (node != NULL && JSON_NODE_HOLDS_OBJECT (node))
            post = mm_json_post (json_node_get_object (node));
        if (post == NULL || g_strcmp0 (id, post->id) != 0)
        {
            if (post != NULL)
                post_free (post);
            g_ptr_array_unref (list);
            goto invalid;
        }
        g_ptr_array_add (list, post);
    }

    return list;

invalid:
    g_set_error_literal (error, G_IO_CHANNEL_ERROR, G_IO_CHANNEL_ERROR_FAILED,
                         "Invalid Mattermost post list");
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

channel_t *
mm_json_channel (JsonObject *object)
{
    const char *id = mm_json_string (object, "id");
    const char *name = mm_json_string (object, "name");
    const char *display = mm_json_string (object, "display_name");
    const char *type = mm_json_string (object, "type");
    g_autofree char *label = NULL;
    channel_t *channel;

    if (id == NULL || *id == '\0' || name == NULL || *name == '\0'
        || type == NULL || type[0] == '\0' || type[1] != '\0')
        return NULL;

    label = model_label (display != NULL && *display != '\0' ? display : name);
    channel = channel_new (label);
    channel->id = g_strdup (id);
    channel->handle = g_strdup (name);
    channel->type = type[0];
    channel->total_posts = MAX (0, mm_json_integer (object, "total_msg_count"));
    channel->last_post_ms = MAX (0, mm_json_integer (object, "last_post_at"));
    return channel;
}

/* --------------------------------------------------------------------------------------------- */

GPtrArray *
mm_json_channels (JsonNode *root, GError **error)
{
    JsonArray *array;
    GPtrArray *channels;
    guint i;

    if (root == NULL || !JSON_NODE_HOLDS_ARRAY (root))
        goto invalid;
    array = json_node_get_array (root);
    channels = g_ptr_array_new_with_free_func (channel_free);
    for (i = 0; i < json_array_get_length (array); i++)
    {
        JsonNode *node = json_array_get_element (array, i);
        JsonObject *object = JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
        channel_t *channel = object != NULL ? mm_json_channel (object) : NULL;

        if (channel == NULL)
        {
            g_ptr_array_unref (channels);
            goto invalid;
        }
        if (mm_json_integer (object, "delete_at") != 0)
        {
            channel_free (channel);
            continue;
        }
        g_ptr_array_add (channels, channel);
    }

    return channels;

invalid:
    g_set_error_literal (error, G_IO_CHANNEL_ERROR, G_IO_CHANNEL_ERROR_FAILED,
                         "Invalid Mattermost channel list");
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

static char *
mm_json_body (JsonObject *object)
{
    JsonNode *root = json_node_new (JSON_NODE_OBJECT);
    JsonGenerator *generator = json_generator_new ();
    char *data;

    json_node_take_object (root, object);
    json_generator_set_root (generator, root);
    data = json_generator_to_data (generator, NULL);
    json_node_unref (root);
    g_object_unref (generator);
    return data;
}

/* --------------------------------------------------------------------------------------------- */

char *
mm_json_post_body (const char *channel_id, const char *message, const char *pending_id,
                   const char *root_id, const GPtrArray *file_ids)
{
    JsonObject *object = json_object_new ();

    json_object_set_string_member (object, "channel_id", channel_id);
    json_object_set_string_member (object, "message", message);
    json_object_set_string_member (object, "root_id", root_id != NULL ? root_id : "");
    json_object_set_string_member (object, "pending_post_id", pending_id);
    if (file_ids != NULL)
    {
        JsonArray *ids = json_array_new ();

        for (guint i = 0; i < file_ids->len; i++)
            json_array_add_string_element (ids, g_ptr_array_index ((GPtrArray *) file_ids, i));
        json_object_set_array_member (object, "file_ids", ids);
    }
    return mm_json_body (object);
}

/* --------------------------------------------------------------------------------------------- */

char *
mm_json_edit_body (const char *message)
{
    JsonObject *object = json_object_new ();

    json_object_set_string_member (object, "message", message);
    return mm_json_body (object);
}

/* --------------------------------------------------------------------------------------------- */

char *
mm_json_uploaded_id (JsonObject *object)
{
    JsonArray *infos = mm_json_array (object, "file_infos");
    JsonNode *node = infos != NULL && json_array_get_length (infos) != 0
        ? json_array_get_element (infos, 0) : NULL;

    return node != NULL && JSON_NODE_HOLDS_OBJECT (node)
        ? g_strdup (mm_json_string (json_node_get_object (node), "id")) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

char *
mm_json_search_body (const char *terms)
{
    JsonObject *object = json_object_new ();

    json_object_set_string_member (object, "terms", terms);
    json_object_set_boolean_member (object, "is_or_search", FALSE);
    return mm_json_body (object);
}

/* --------------------------------------------------------------------------------------------- */

char *
mm_json_term_body (const char *term)
{
    JsonObject *object = json_object_new ();

    json_object_set_string_member (object, "term", term);
    return mm_json_body (object);
}

/* --------------------------------------------------------------------------------------------- */

char *
mm_json_member_body (const char *user_id)
{
    JsonObject *object = json_object_new ();

    json_object_set_string_member (object, "user_id", user_id);
    return mm_json_body (object);
}

/* --------------------------------------------------------------------------------------------- */

char *
mm_json_direct_body (const char *user_id, const char *other_id)
{
    g_autoptr (JsonGenerator) generator = json_generator_new ();
    JsonNode *root = json_node_new (JSON_NODE_ARRAY);
    JsonArray *array = json_array_new ();
    char *data;

    json_array_add_string_element (array, user_id);
    json_array_add_string_element (array, other_id);
    json_node_take_array (root, array);
    json_generator_set_root (generator, root);
    data = json_generator_to_data (generator, NULL);
    json_node_unref (root);
    return data;
}

/* --------------------------------------------------------------------------------------------- */

char *
mm_json_channel_body (const char *team_id, const char *handle, const char *name,
                      gboolean private_channel)
{
    JsonObject *object = json_object_new ();

    json_object_set_string_member (object, "team_id", team_id);
    json_object_set_string_member (object, "name", handle);
    json_object_set_string_member (object, "display_name", name);
    json_object_set_string_member (object, "type", private_channel ? "P" : "O");
    return mm_json_body (object);
}

/* --------------------------------------------------------------------------------------------- */

char *
mm_json_view_body (const char *channel_id)
{
    JsonObject *object = json_object_new ();

    json_object_set_string_member (object, "channel_id", channel_id);
    return mm_json_body (object);
}

/* --------------------------------------------------------------------------------------------- */

char *
mm_json_password_body (const char *id, const char *password, const char *mfa)
{
    JsonObject *object = json_object_new ();

    json_object_set_string_member (object, "login_id", id);
    json_object_set_string_member (object, "password", password);
    if (mfa != NULL && *mfa != '\0')
        json_object_set_string_member (object, "token", mfa);
    return mm_json_body (object);
}


/* --------------------------------------------------------------------------------------------- */

char *
mm_json_ws_challenge (const char *token)
{
    JsonObject *object = json_object_new ();
    JsonObject *data = json_object_new ();

    json_object_set_int_member (object, "seq", 1);
    json_object_set_string_member (object, "action", "authentication_challenge");
    json_object_set_string_member (data, "token", token);
    json_object_set_object_member (object, "data", data);
    return mm_json_body (object);
}

/* turbomost: JSON payloads from the Mattermost REST API. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <string.h>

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

JsonArray *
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

/* A property that is true: the server has some of them as words */
static gboolean
mm_json_true (JsonObject *object, const char *member)
{
    JsonNode *node = object != NULL ? json_object_get_member (object, member) : NULL;

    return node != NULL
        && ((json_node_get_value_type (node) == G_TYPE_BOOLEAN && json_node_get_boolean (node))
            || (json_node_get_value_type (node) == G_TYPE_STRING
                && g_strcmp0 (json_node_get_string (node), "true") == 0));
}

/* --------------------------------------------------------------------------------------------- */

/* A copy of a string, or of a number; NULL for one with nothing in it. The spaces before it stay:
   Markdown has code so. */
static char *
mm_json_text (JsonObject *object, const char *member)
{
    JsonNode *node = json_object_get_member (object, member);
    const GType type = node != NULL ? json_node_get_value_type (node) : G_TYPE_INVALID;
    char *text = NULL;

    if (type == G_TYPE_STRING)
        text = g_strdup (json_node_get_string (node));
    else if (type == G_TYPE_INT64)
        text = g_strdup_printf ("%" G_GINT64_FORMAT, json_node_get_int (node));
    else if (type == G_TYPE_DOUBLE)
        text = g_strdup_printf ("%g", json_node_get_double (node));
    else if (type == G_TYPE_BOOLEAN)
        text = g_strdup (json_node_get_boolean (node) ? "true" : "false");
    if (text != NULL && *g_strchomp (text) == '\0')
        g_clear_pointer (&text, g_free);
    return text;
}

/* --------------------------------------------------------------------------------------------- */

/* The name a message of a webhook has in place of that of the user the webhook belongs to */
static char *
mm_json_webhook_name (JsonObject *props)
{
    g_autofree char *name = NULL;

    if (!mm_json_true (props, "from_webhook"))
        return NULL;
    name = mm_json_text (props, "override_username");
    if (name == NULL)
        name = mm_json_text (props, "webhook_display_name");
    return name != NULL ? model_label (name) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

static GPtrArray *
mm_json_post_attachments (JsonObject *props)
{
    JsonArray *array = props != NULL ? mm_json_array (props, "attachments") : NULL;
    GPtrArray *attachments = NULL;

    for (guint i = 0; array != NULL && i < json_array_get_length (array); i++)
    {
        JsonNode *node = json_array_get_element (array, i);
        JsonObject *object = JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
        JsonArray *fields = object != NULL ? mm_json_array (object, "fields") : NULL;
        g_autoptr (GString) text = g_string_new (NULL);
        g_autofree char *author = NULL;
        g_autofree char *body = NULL;
        gboolean first_field = TRUE;
        post_attachment_t *a;

        if (object == NULL)
            continue;
        a = g_new0 (post_attachment_t, 1);
        a->color = mm_json_text (object, "color");
        a->pretext = mm_json_text (object, "pretext");
        a->title = mm_json_text (object, "title");
        a->link = mm_json_text (object, "title_link");
        a->footer = mm_json_text (object, "footer");
        author = mm_json_text (object, "author_name");
        body = mm_json_text (object, "text");

        if (author != NULL)
            g_string_append (text, author);
        if (body != NULL)
            g_string_append_printf (text, "%s%s", text->len != 0 ? "\n" : "", body);
        for (guint j = 0; fields != NULL && j < json_array_get_length (fields); j++)
        {
            JsonNode *each = json_array_get_element (fields, j);
            JsonObject *field = JSON_NODE_HOLDS_OBJECT (each) ? json_node_get_object (each) : NULL;
            g_autofree char *name = field != NULL ? mm_json_text (field, "title") : NULL;
            g_autofree char *value = field != NULL ? mm_json_text (field, "value") : NULL;

            if (name == NULL && value == NULL)
                continue;
            // A line each, after a gap
            if (text->len != 0)
                g_string_append (text, first_field ? "\n\n" : "\n");
            first_field = FALSE;
            if (name != NULL)
                g_string_append_printf (text, "**%s:**%s", name, value != NULL ? " " : "");
            if (value != NULL)
                g_string_append (text, value);
        }
        // The fallback is for those who show nothing else of it.
        if (text->len == 0 && a->title == NULL && a->pretext == NULL)
        {
            g_autofree char *fallback = mm_json_text (object, "fallback");

            if (fallback != NULL)
                g_string_append (text, fallback);
        }
        if (text->len != 0)
            a->text = g_strdup (text->str);
        if (a->text == NULL && a->title == NULL && a->pretext == NULL && a->footer == NULL)
        {
            post_attachment_free (a);
            continue;
        }
        if (attachments == NULL)
            attachments = g_ptr_array_new_with_free_func (post_attachment_free);
        g_ptr_array_add (attachments, a);
    }
    return attachments;
}

/* --------------------------------------------------------------------------------------------- */

/* The pages of the links in the message, as the server found them, after the attachments */
static GPtrArray *
mm_json_post_previews (JsonObject *metadata, GPtrArray *attachments)
{
    JsonArray *embeds = metadata != NULL ? mm_json_array (metadata, "embeds") : NULL;

    for (guint i = 0; embeds != NULL && i < json_array_get_length (embeds); i++)
    {
        JsonNode *node = json_array_get_element (embeds, i);
        JsonObject *embed = JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
        JsonObject *data = mm_json_object (embed, "data");
        g_autofree char *url = embed != NULL ? mm_json_text (embed, "url") : NULL;
        g_autofree char *title = NULL;
        g_autofree char *about = NULL;
        post_attachment_t *a;

        if (embed == NULL || data == NULL || g_strcmp0 (mm_json_string (embed, "type"), "opengraph") != 0)
            continue;
        if (url == NULL)
            url = mm_json_text (data, "url");
        title = mm_json_text (data, "title");
        about = mm_json_text (data, "description");
        // A page that tells nothing of itself is the link alone.
        if (title == NULL && about == NULL)
            continue;
        a = g_new0 (post_attachment_t, 1);
        a->preview = TRUE;
        a->site = mm_json_text (data, "site_name");
        a->title = g_steal_pointer (&title);
        a->link = g_steal_pointer (&url);
        a->text = g_steal_pointer (&about);  // plain text, not Markdown
        if (attachments == NULL)
            attachments = g_ptr_array_new_with_free_func (post_attachment_free);
        g_ptr_array_add (attachments, a);
    }
    return attachments;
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
        quote->author = mm_json_webhook_name (mm_json_object (post, "props"));
        quote->named = quote->author != NULL;
        if (!quote->named)
            quote->author = g_strdup (user_id);
        quote->time_ms = mm_json_integer (post, "create_at");
        {
            post_t *shown = post_new (0, NULL, message);

            shown->attachments = mm_json_post_attachments (mm_json_object (post, "props"));
            quote->text = post_whole_text (shown);
            post_free (shown);
        }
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
        for (guint j = 0; reactions != NULL && j < reactions->len && name != NULL; j++)
        {
            const post_reaction_t *each = g_ptr_array_index (reactions, j);

            if (strcmp (each->name, name) == 0 && strcmp (each->user_id, user_id) == 0)
                name = NULL;
        }
        if (name == NULL)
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
    JsonObject *props = mm_json_object (object, "props");
    g_autofree char *webhook_name = NULL;
    post_t *post;

    if (id == NULL || *id == '\0' || user_id == NULL || *user_id == '\0'
        || message == NULL || created <= 0 || created >= G_GINT64_CONSTANT (253402300800000))
        return NULL;

    webhook_name = mm_json_webhook_name (props);
    post = post_new (created, webhook_name != NULL ? webhook_name : user_id, message);
    post->named = webhook_name != NULL;
    post->webhook = mm_json_true (props, "from_webhook");
    post->ephemeral = g_strcmp0 (mm_json_string (object, "type"), "system_ephemeral") == 0;
    post->bot = post->webhook || mm_json_true (props, "from_bot");
    post->attachments = mm_json_post_attachments (props);
    post->id = g_strdup (id);
    post->user_id = g_strdup (user_id);
    post->channel_id = g_strdup (mm_json_string (object, "channel_id"));
    if (root_id != NULL && *root_id != '\0')
        post->root_id = g_strdup (root_id);
    post->reply_count = (guint) CLAMP (mm_json_integer (object, "reply_count"), 0, G_MAXUINT);
    post->pinned = mm_json_true (object, "is_pinned");
    post->pending_id = g_strdup (mm_json_string (object, "pending_post_id"));
    const gint64 deleted = mm_json_integer (object, "delete_at");

    post->edit_ms = mm_json_integer (object, "edit_at");
    post->update_ms = MAX (MAX (created, deleted), MAX (post->edit_ms, mm_json_integer (object, "update_at")));
    post->deleted = deleted > 0;
    post->files = mm_json_post_files (object);
    post->quote = mm_json_post_quote (mm_json_object (object, "metadata"));
    post->reactions = mm_json_post_reactions (mm_json_object (object, "metadata"));
    post->attachments = mm_json_post_previews (mm_json_object (object, "metadata"), post->attachments);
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
        // The history has none of these; they would move the place it is asked for from.
        if (post->ephemeral)
        {
            post_free (post);
            continue;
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

/* The header of a channel in its JSON; NULL for none */

char *
mm_json_channel_header (JsonObject *object)
{
    const char *header = mm_json_string (object, "header");

    return header != NULL && *header != '\0' ? g_strdup (header) : NULL;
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
    channel->header = mm_json_channel_header (object);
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
mm_json_command_body (const char *channel_id, const char *team_id, const char *root_id, const char *command)
{
    JsonObject *object = json_object_new ();

    json_object_set_string_member (object, "channel_id", channel_id);
    json_object_set_string_member (object, "team_id", team_id);
    if (root_id != NULL)
        json_object_set_string_member (object, "root_id", root_id);
    json_object_set_string_member (object, "command", command);
    return mm_json_body (object);
}

/* --------------------------------------------------------------------------------------------- */

char *
mm_json_reaction_body (const char *user_id, const char *post_id, const char *name)
{
    JsonObject *object = json_object_new ();

    json_object_set_string_member (object, "user_id", user_id);
    json_object_set_string_member (object, "post_id", post_id);
    json_object_set_string_member (object, "emoji_name", name);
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
mm_json_header_body (const char *header)
{
    JsonObject *object = json_object_new ();

    json_object_set_string_member (object, "header", header);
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
mm_json_saved_body (const char *me, const char *post_id)
{
    JsonArray *array = json_array_new ();
    JsonObject *object = json_object_new ();
    JsonNode *root = json_node_new (JSON_NODE_ARRAY);
    JsonGenerator *generator = json_generator_new ();
    char *data;

    json_object_set_string_member (object, "user_id", me);
    json_object_set_string_member (object, "category", "flagged_post");
    json_object_set_string_member (object, "name", post_id);
    json_object_set_string_member (object, "value", "true");
    json_array_add_object_element (array, object);
    json_node_take_array (root, array);
    json_generator_set_root (generator, root);
    data = json_generator_to_data (generator, NULL);
    json_node_unref (root);
    g_object_unref (generator);
    return data;
}

/* --------------------------------------------------------------------------------------------- */

char *
mm_json_search_page_body (const char *terms, int page, int per_page)
{
    JsonObject *object = json_object_new ();

    json_object_set_string_member (object, "terms", terms);
    json_object_set_boolean_member (object, "is_or_search", FALSE);
    json_object_set_int_member (object, "page", page);
    json_object_set_int_member (object, "per_page", per_page);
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
mm_json_ws_typing (gint64 seq, const char *channel_id, const char *root_id)
{
    JsonObject *object = json_object_new ();
    JsonObject *data = json_object_new ();

    json_object_set_int_member (object, "seq", seq);
    json_object_set_string_member (object, "action", "user_typing");
    json_object_set_string_member (data, "channel_id", channel_id);
    json_object_set_string_member (data, "parent_id", root_id != NULL ? root_id : "");
    json_object_set_object_member (object, "data", data);
    return mm_json_body (object);
}

/* --------------------------------------------------------------------------------------------- */

char *
mm_json_status_body (const char *user_id, const char *status)
{
    JsonObject *object = json_object_new ();

    json_object_set_string_member (object, "user_id", user_id);
    json_object_set_string_member (object, "status", status);
    return mm_json_body (object);
}

/* --------------------------------------------------------------------------------------------- */

char *
mm_json_ids_body (const GPtrArray *ids)
{
    JsonArray *array = json_array_new ();
    JsonNode *root = json_node_new (JSON_NODE_ARRAY);
    g_autoptr (JsonGenerator) generator = json_generator_new ();
    char *data;

    for (guint i = 0; i < ids->len; i++)
        json_array_add_string_element (array, g_ptr_array_index ((GPtrArray *) ids, i));
    json_node_take_array (root, array);
    json_generator_set_root (generator, root);
    data = json_generator_to_data (generator, NULL);
    json_node_unref (root);
    return data;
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

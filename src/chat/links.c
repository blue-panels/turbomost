/* turbomost: links to messages, opened here and not in the browser. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/chat/private.h"

#define POST_ID_LENGTH 26  // of the IDs of Mattermost

/* --------------------------------------------------------------------------------------------- */

/* The port of an address, 443 when https leaves it out */
static int
chat_port (GUri *uri)
{
    return g_uri_get_port (uri) >= 0 ? g_uri_get_port (uri)
        : g_ascii_strcasecmp (g_uri_get_scheme (uri), "https") == 0 ? 443 : 80;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_same_site (GUri *one, GUri *other)
{
    return g_ascii_strcasecmp (g_uri_get_host (one), g_uri_get_host (other)) == 0
        && chat_port (one) == chat_port (other);
}

/* --------------------------------------------------------------------------------------------- */

/* The server of a link to a message, https://host/team/pl/ID, and the ID; NULL for another link */
static chat_server_t *
chat_permalink (const char *url, char **post_id)
{
    g_autoptr (GUri) uri = g_uri_parse (url, G_URI_FLAGS_NONE, NULL);
    g_auto (GStrv) parts = NULL;
    guint count;
    const char *id;

    *post_id = NULL;
    if (uri == NULL || g_uri_get_host (uri) == NULL
        || g_ascii_strcasecmp (g_uri_get_scheme (uri), "https") != 0)
        return NULL;
    parts = g_strsplit (g_uri_get_path (uri), "/", -1);
    count = g_strv_length (parts);
    // A slash at the end leaves an empty part.
    if (count != 0 && *parts[count - 1] == '\0')
        count--;
    if (count < 2 || strcmp (parts[count - 2], "pl") != 0)
        return NULL;
    id = parts[count - 1];
    if (strlen (id) != POST_ID_LENGTH || strspn (id, "abcdefghijklmnopqrstuvwxyz0123456789") != POST_ID_LENGTH)
        return NULL;

    // Servers may share a site under paths of their own: the longest path that the link is in wins.
    chat_server_t *found = NULL;
    gsize found_length = 0;

    for (guint i = 0; i < chat.servers->len; i++)
    {
        chat_server_t *server = g_ptr_array_index (chat.servers, i);
        g_autoptr (GUri) host = g_uri_parse (server->host, G_URI_FLAGS_NONE, NULL);
        g_autofree char *base = NULL;
        gsize length;

        if (server->session == NULL || host == NULL || g_uri_get_host (host) == NULL
            || !chat_same_site (uri, host))
            continue;
        base = g_strdup (g_uri_get_path (host));
        length = strlen (base);
        while (length != 0 && base[length - 1] == '/')
            base[--length] = '\0';
        if (strncmp (g_uri_get_path (uri), base, length) != 0 || g_uri_get_path (uri)[length] != '/')
            continue;
        if (found == NULL || length > found_length)
        {
            found = server;
            found_length = length;
        }
    }
    if (found != NULL)
        *post_id = g_strdup (id);
    return found;
}

/* --------------------------------------------------------------------------------------------- */

/* Go to a message of a channel in the tree: in the feed, or in its thread. FALSE if the channel
   is not there. */
gboolean
chat_open_post (channel_t *channel, const char *id, const char *root_id)
{
    mctree_node_t *node = chat_tree_find (chat.tree->root, channel);
    g_autofree char *post = g_strdup (id);
    g_autofree char *root = g_strdup (root_id);

    if (node == NULL)
        return FALSE;
    chat_remember_place ();
    chat_open_node (node);
    chat_go_to_post (post, root);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

void
chat_open_link (const char *url)
{
    g_autofree char *id = NULL;
    chat_server_t *server = chat_permalink (url, &id);
    const GPtrArray *channels = server != NULL ? mm_session_channels (server->session) : NULL;

    // A link clicked before that is still asked for is not gone to any more.
    g_clear_pointer (&chat.link_url, g_free);
    g_clear_pointer (&chat.link_post, g_free);
    if (server == NULL)
    {
        browser_open (url);
        return;
    }
    // A message loaded is gone to at once.
    for (guint i = 0; channels != NULL && i < channels->len; i++)
    {
        channel_t *channel = g_ptr_array_index ((GPtrArray *) channels, i);

        for (guint j = 0; j < channel->posts->len; j++)
        {
            const post_t *post = g_ptr_array_index (channel->posts, j);

            if (g_strcmp0 (post->id, id) == 0 && !post->deleted && chat_open_post (channel, id, post->root_id))
                return;
        }
    }
    // The server tells where another one is, and the browser opens one in no channel of the user.
    chat.link_url = g_strdup (url);
    chat.link_post = g_strdup (id);
    mm_session_locate (server->session, id);
}

/* --------------------------------------------------------------------------------------------- */

/* Where a command leads: a message of the server, or a page of the web */
void
chat_go_to_address (const chat_server_t *server, const char *address)
{
    g_autofree char *url = NULL;
    g_autoptr (GUri) uri = NULL;

    if (*address == '/' && address[1] != '/')
        url = g_strconcat (server->host, g_str_has_suffix (server->host, "/") ? address + 1 : address, (char *) NULL);
    else
        url = g_strdup (address);
    uri = g_uri_parse (url, G_URI_FLAGS_NONE, NULL);
    if (uri != NULL && g_uri_get_host (uri) != NULL
        && (g_ascii_strcasecmp (g_uri_get_scheme (uri), "https") == 0
            || g_ascii_strcasecmp (g_uri_get_scheme (uri), "http") == 0))
        chat_open_link (url);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_link_located (const chat_server_t *server)
{
    const char *post_id, *root_id;
    const char *channel_id = mm_session_located (server->session, &post_id, &root_id);
    const GPtrArray *channels = mm_session_channels (server->session);
    g_autofree char *url = NULL;

    // The answer about a link clicked before is not for the last one.
    if (chat.link_url == NULL || g_strcmp0 (post_id, chat.link_post) != 0)
        return;
    url = g_steal_pointer (&chat.link_url);
    g_clear_pointer (&chat.link_post, g_free);
    for (guint i = 0; channel_id != NULL && i < channels->len; i++)
    {
        channel_t *channel = g_ptr_array_index ((GPtrArray *) channels, i);

        if (g_strcmp0 (channel->id, channel_id) == 0 && chat_open_post (channel, post_id, root_id))
            return;
    }
    browser_open (url);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_place_free (gpointer data)
{
    chat_place_t *place = data;

    g_free (place->channel);
    g_free (place->post_id);
    g_free (place->thread_id);
    g_free (place);
}

/* --------------------------------------------------------------------------------------------- */

/* Where the user is; NULL with no channel */
static chat_place_t *
chat_place_here (void)
{
    const post_t *post = feed_selected_post (chat_active_feed ());
    chat_place_t *place;

    if (chat.channel == NULL)
        return NULL;
    place = g_new0 (chat_place_t, 1);
    place->channel = g_strdup (chat.channel->id != NULL ? chat.channel->id : chat.channel->name);
    place->post_id = post != NULL ? g_strdup (post->id) : NULL;
    // The message selected is of the thread only when the thread has the focus.
    place->thread_id = chat.thread_active ? g_strdup (chat.thread_id) : NULL;
    return place;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_same_place (const chat_place_t *one, const chat_place_t *other)
{
    return g_strcmp0 (one->channel, other->channel) == 0 && g_strcmp0 (one->post_id, other->post_id) == 0
        && g_strcmp0 (one->thread_id, other->thread_id) == 0;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_push_place (GPtrArray *places, chat_place_t *place)
{
    enum { PLACES = 50 };

    if (place == NULL)
        return;
    if (places->len != 0 && chat_same_place (g_ptr_array_index (places, places->len - 1), place))
    {
        chat_place_free (place);
        return;
    }
    if (places->len == PLACES)
        g_ptr_array_remove_index (places, 0);
    g_ptr_array_add (places, place);
}

/* --------------------------------------------------------------------------------------------- */

/* Before a jump to another message or channel: Back comes here again. */
void
chat_remember_place (void)
{
    if (chat.back == NULL)
    {
        chat.back = g_ptr_array_new_with_free_func (chat_place_free);
        chat.forward = g_ptr_array_new_with_free_func (chat_place_free);
    }
    chat_push_place (chat.back, chat_place_here ());
    g_ptr_array_set_size (chat.forward, 0);
}

/* --------------------------------------------------------------------------------------------- */

/* FALSE if its channel is not in the tree any more */
static gboolean
chat_go_to_place (const chat_place_t *place)
{
    g_autoptr (GPtrArray) all = chat_all_channels ();
    mctree_node_t *node = NULL;

    for (guint i = 0; i < all->len && node == NULL; i++)
    {
        const channel_t *channel = g_ptr_array_index (all, i);

        if (g_strcmp0 (channel->id != NULL ? channel->id : channel->name, place->channel) == 0)
            node = chat_tree_find (chat.tree->root, channel);
    }
    if (node == NULL)
        return FALSE;
    chat_open_node (node);
    if (place->thread_id != NULL)
        chat_go_to_post (place->post_id != NULL ? place->post_id : place->thread_id, place->thread_id);
    else if (place->post_id != NULL)
        chat_go_to_post (place->post_id, NULL);
    else
        widget_select (WIDGET (chat.area));
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

/* Back (-1) to where a jump came from, or forward (1) again */
void
chat_history_step (int direction)
{
    GPtrArray *from = direction < 0 ? chat.back : chat.forward;
    GPtrArray *to = direction < 0 ? chat.forward : chat.back;

    while (from != NULL && from->len != 0)
    {
        chat_place_t *place = g_ptr_array_steal_index (from, from->len - 1);
        chat_place_t *here = chat_place_here ();
        const gboolean gone = chat_go_to_place (place);

        chat_place_free (place);
        if (gone)
        {
            chat_push_place (to, here);
            widget_draw (WIDGET (chat.dlg));
            return;
        }
        // A channel left is passed over.
        if (here != NULL)
            chat_place_free (here);
    }
}

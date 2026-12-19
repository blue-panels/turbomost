/* turbomost: the tree of the channels. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/chat/private.h"

#define THREADS_KEY "threads:"  // no name of a branch
#define SCHEDULED_KEY "scheduled:"

/* --------------------------------------------------------------------------------------------- */

mctree_node_t *
chat_tree_current (void)
{
    void *node = NULL;

    listbox_get_current (chat.list, NULL, &node);
    return node;
}

/* --------------------------------------------------------------------------------------------- */

/* The server of a branch of the tree, NULL for another branch */
static const chat_server_t *
chat_tree_server (const mctree_node_t *node)
{
    for (guint i = 0; chat_many_servers () && node->parent == chat.tree->root
         && i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (strcmp (server->host, node->key) == 0)
            return server;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* The node of the threads of a server, which is NULL in the demo */
gboolean
chat_tree_is_threads (const mctree_node_t *node, const chat_server_t **server)
{
    if (node == NULL || node->data != NULL || g_strcmp0 (node->key, THREADS_KEY) != 0)
        return FALSE;
    if (server != NULL)
        *server = chat.servers->len == 0 ? NULL
            : chat_many_servers () ? chat_tree_server (node->parent) : g_ptr_array_index (chat.servers, 0);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

const mctree_node_t *
chat_tree_threads (const chat_server_t *server)
{
    const mctree_node_t *parent = chat.tree->root;

    for (guint i = 0; chat_many_servers () && i < mctree_node_child_count (chat.tree->root); i++)
    {
        const mctree_node_t *each = g_ptr_array_index (chat.tree->root->children, i);

        if (chat_tree_server (each) == server)
            parent = each;
    }
    for (guint i = 0; i < mctree_node_child_count (parent); i++)
        if (chat_tree_is_threads (g_ptr_array_index (parent->children, i), NULL))
            return g_ptr_array_index (parent->children, i);
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_tree_add_threads (mctree_node_t *parent, const chat_server_t *server)
{
    if (chat_threads_of (server) != NULL)
        (void) mctree_model_add_node (chat.tree, parent, MCTREE_NODE_SCALAR, THREADS_KEY, _ ("Threads"));
}

/* --------------------------------------------------------------------------------------------- */

/* The node of the messages sent later of a server */
gboolean
chat_tree_is_scheduled (const mctree_node_t *node, const chat_server_t **server)
{
    if (node == NULL || node->data != NULL || g_strcmp0 (node->key, SCHEDULED_KEY) != 0)
        return FALSE;
    if (server != NULL)
        *server = chat.servers->len == 0 ? NULL
            : chat_many_servers () ? chat_tree_server (node->parent) : g_ptr_array_index (chat.servers, 0);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

/* Only while there are some */
static void
chat_tree_add_scheduled (mctree_node_t *parent, const chat_server_t *server)
{
    // NULL: the demo, which keeps them with no server
    if ((server != NULL || chat.servers->len == 0) && chat_scheduled_count (server, NULL) != 0)
        (void) mctree_model_add_node (chat.tree, parent, MCTREE_NODE_SCALAR, SCHEDULED_KEY, _ ("Scheduled"));
}

/* --------------------------------------------------------------------------------------------- */

/* What stands after the name of a channel or a server; "!" for a server with no connection */
static char *
chat_tree_badge (const mctree_node_t *node)
{
    const chat_server_t *server = chat_tree_server (node);
    const channel_t *channel = node->data;
    gint64 mentions = channel != NULL ? channel->mentions : 0;
    gint64 unread = channel != NULL ? channel->unread : 0;

    if (server != NULL && !server->online)
        return g_strdup (" [!]");
    for (guint i = 0; server != NULL && server->listed
         && i < mm_session_channels (server->session)->len; i++)
    {
        const channel_t *each =
            g_ptr_array_index ((GPtrArray *) mm_session_channels (server->session), i);

        mentions += each->mentions;
        unread += each->unread;
    }
    if (mentions > 0)
        return g_strdup_printf (" [@%" G_GINT64_FORMAT "]", mentions);
    // A channel has its count before it, as ❸.
    return unread > 0 && channel == NULL ? g_strdup_printf (" [%" G_GINT64_FORMAT "]", unread) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

void
chat_tree_refresh (const mctree_node_t *selected)
{
    GArray *rows = mctree_model_build_visible_rows (chat.tree);
    int current = 0;
    const int previous_top = chat.list->top;
    const gboolean same_selection = selected == chat_tree_current ();
    g_autofree char *search = chat.list->search != NULL ? g_strdup (chat.list->search->str) : NULL;
    guint i;

    chat.tree_cols = WIDGET (chat.list)->rect.cols;
    listbox_remove_list (chat.list);
    for (i = 0; i < rows->len; i++)
    {
        const mctree_visible_row_t *row = &g_array_index (rows, mctree_visible_row_t, i);
        mctree_node_t *node = row->node;
        const channel_t *channel = node->data;
        const char *marker = "";
        const char *name = channel != NULL ? channel->name
            : node->value != NULL ? node->value : node->key;
        g_autofree char *badge = chat_tree_badge (node);
        char *label;

        if (mctree_node_expandable (node))
            marker = node->expanded ? chat.glyph_open : chat.glyph_closed;
        else if (channel != NULL && channel->type == 'D')
            marker = chat.glyph_direct;
        else if (channel != NULL && channel->type == 'G')
            marker = chat.glyph_group;
        else if (channel != NULL && channel->type == 'O')
            marker = chat.glyph_public;
        else if (channel != NULL && channel->type == 'P')
            marker = chat.glyph_private;

        // Who is here is told after the name.
        const person_status_t status = channel != NULL ? chat_channel_status (channel) : PERSON_UNKNOWN;

        // A channel starts with the count of the messages written to the user, ❸, a ● for others
        // not read, or as wide a gap.
        const chat_server_t *server = NULL;
        gboolean late = FALSE;
        const gboolean scheduled = chat_tree_is_scheduled (node, &server);
        const gboolean threads = scheduled || chat_tree_is_threads (node, &server);
        gint64 unread = 0, mentions = 0;

        // The count of those to be sent later, black if one of them could not go
        if (scheduled)
        {
            const guint count = chat_scheduled_count (server, &late);

            *(late ? &mentions : &unread) = count;
        }
        else if (threads)
            chat_threads_count (server, &unread, &mentions);

        // What is written to the user is black, ❸; the rest light, ⑦.
        const gint64 personal = threads ? mentions : channel != NULL ? chat_personal_count (channel) : 0;
        const gint64 other = threads ? unread : channel != NULL ? channel->unread : 0;
        const char *count = threads || channel != NULL
            ? (personal > 0 ? chat_count_glyph (personal) : chat_quiet_count_glyph (other)) : NULL;
        const char *lead = channel == NULL && !threads ? "" : count != NULL ? count : " ";

        GString *text = g_string_new (NULL);
        int name_first;

        g_string_append_printf (text, "%*s%s%s%s%s", row->depth, "", lead, *lead != '\0' ? " " : "",
                                marker, *marker != '\0' ? " " : "");
        name_first = (int) text->len;
        // The status stands at the right edge: a long name is cut short for it.
        if (status != PERSON_UNKNOWN)
        {
            // The list draws its rows two columns narrower than it is.
            const int room = WIDGET (chat.list)->rect.cols - 2 - str_term_width1 (text->str) - 2
                - (badge != NULL ? str_term_width1 (badge) : 0);

            g_string_append (text, str_term_width1 (name) > room ? str_trunc (name, MAX (1, room)) : name);
        }
        else
            g_string_append (text, name);
        {
            const int name_end = (int) text->len;
            int status_at = 0;

            // The count of the mentions before the status, which is at the edge
            g_string_append (text, badge != NULL ? badge : "");
            if (status != PERSON_UNKNOWN)
            {
                const int gap = WIDGET (chat.list)->rect.cols - 2 - str_term_width1 (text->str) - 1;

                g_string_append_printf (text, "%*s", MAX (1, gap), "");
                status_at = (int) text->len;
                g_string_append (text, chat_status_glyph (status));
            }
            label = g_string_free (text, FALSE);
            listbox_add_item_take (chat.list, LISTBOX_APPEND_AT_END, 0, label, node, FALSE);
            listbox_set_emphasis (chat.list, (int) i, node->data == NULL && !threads);
            if (count != NULL)
                listbox_add_mark (chat.list, (int) i, row->depth, row->depth + (int) strlen (count),
                                  personal > 0 ? chat.unread_color : chat.quiet_color);
            // A channel with an alert of its own, every message told of, has its name in magenta.
            if (channel != NULL && channel->notify == NOTIFY_ALL)
                listbox_add_mark (chat.list, (int) i, name_first, name_end, chat.alert_color);
            // The marks from the left to the right
            if (status != PERSON_UNKNOWN)
                listbox_add_mark (chat.list, (int) i, status_at,
                                  status_at + (int) strlen (chat_status_glyph (status)), chat.status_colors[status]);
        }
        if (node == selected)
            current = (int) i;
    }
    g_array_free (rows, TRUE);
    if (search != NULL)
    {
        send_message (chat.list, NULL, MSG_ACTION, CK_Search, NULL);
        g_string_assign (chat.list->search, search);
    }
    listbox_set_current (chat.list, current);
    listbox_scroll_to (chat.list, same_selection ? previous_top : chat.list->top);
    // Drawn now: the rules of the channels come after the window was drawn with the tree before,
    // and the tree would wait for something else to draw it.
    widget_draw (WIDGET (chat.list));
}

/* --------------------------------------------------------------------------------------------- */

static mctree_node_t *
chat_tree_branch (mctree_node_t *parent, const char *key, const char *name)
{
    guint i;

    for (i = 0; i < mctree_node_child_count (parent); i++)
    {
        mctree_node_t *child = g_ptr_array_index (parent->children, i);

        if (child->data == NULL && g_strcmp0 (child->key, key) == 0)
            return child;
    }

    mctree_node_t *branch =
        mctree_model_add_node (chat.tree, parent, MCTREE_NODE_OBJECT, key, name);
    mctree_node_expand (chat.tree, branch);
    return branch;
}

/* --------------------------------------------------------------------------------------------- */

/* The only team of the channels, which needs no branch */
static const char *
chat_only_team (const GPtrArray *channels)
{
    const channel_t *first;

    if (channels->len == 0)
        return NULL;
    first = g_ptr_array_index ((GPtrArray *) channels, 0);
    for (guint i = 1; i < channels->len; i++)
        if (g_strcmp0 (((const channel_t *) g_ptr_array_index ((GPtrArray *) channels, i))->team_id,
                       first->team_id) != 0)
            return NULL;
    return first->team;
}

/* --------------------------------------------------------------------------------------------- */

/* What a channel is known by in the settings */
static const char *
chat_channel_key (const channel_t *channel)
{
    return channel->id != NULL ? channel->id : channel->name;
}

/* --------------------------------------------------------------------------------------------- */

/* The keys of the channels pinned, in their order */
static char **
chat_pinned (void)
{
    char **keys = mc_config_has_param (mc_global.main_config, CONFIG_APP_SECTION, "pinned")
        ? mc_config_get_string_list (mc_global.main_config, CONFIG_APP_SECTION, "pinned", NULL) : NULL;

    return keys != NULL ? keys : g_new0 (char *, 1);
}

/* --------------------------------------------------------------------------------------------- */

/* The channels of all servers that are in the tree */
GPtrArray *
chat_all_channels (void)
{
    GPtrArray *all = g_ptr_array_new ();

    for (guint i = 0; i < MAX (1, chat.servers->len); i++)
    {
        const chat_server_t *server =
            chat.servers->len != 0 ? g_ptr_array_index (chat.servers, i) : NULL;
        const GPtrArray *channels = server == NULL ? chat.channels
            : server->listed ? mm_session_channels (server->session) : NULL;

        for (guint j = 0; channels != NULL && j < channels->len; j++)
            g_ptr_array_add (all, g_ptr_array_index ((GPtrArray *) channels, j));
    }
    return all;
}

/* --------------------------------------------------------------------------------------------- */

/* Those pinned are above all and not in their places. */
static void
chat_tree_add_pinned (char **pinned)
{
    g_autoptr (GPtrArray) all = chat_all_channels ();

    for (char **key = pinned; *key != NULL; key++)
        for (guint i = 0; i < all->len; i++)
        {
            channel_t *channel = g_ptr_array_index (all, i);
            mctree_node_t *node;

            if (strcmp (chat_channel_key (channel), *key) != 0)
                continue;
            node = mctree_model_add_node (chat.tree, chat_tree_branch (chat.tree->root, "Pinned", NULL),
                                          MCTREE_NODE_SCALAR, *key, NULL);
            mctree_node_set_data (node, channel, NULL);
            break;
        }
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_direct (const channel_t *c)
{
    return c->type == 'D' || c->type == 'G' || (c->id == NULL && c->name[0] == '@');
}

/* --------------------------------------------------------------------------------------------- */

static gint
chat_newer_first (gconstpointer a, gconstpointer b)
{
    const channel_t *one = *(const channel_t *const *) a;
    const channel_t *other = *(const channel_t *const *) b;

    return one->last_post_ms > other->last_post_ms ? -1 : one->last_post_ms < other->last_post_ms;
}

/* --------------------------------------------------------------------------------------------- */

/* The channels as they come, the direct messages in their places but the newest first, as in
   Mattermost */
static GPtrArray *
chat_tree_order (const GPtrArray *channels)
{
    // Not g_ptr_array_copy (): the copy would free the channels.
    GPtrArray *ordered = g_ptr_array_sized_new (channels->len);
    g_autoptr (GPtrArray) direct = g_ptr_array_new ();
    guint next = 0;

    for (guint i = 0; i < channels->len; i++)
        g_ptr_array_add (ordered, g_ptr_array_index ((GPtrArray *) channels, i));
    for (guint i = 0; i < ordered->len; i++)
        if (chat_direct (g_ptr_array_index (ordered, i)))
            g_ptr_array_add (direct, g_ptr_array_index (ordered, i));
    // Stable: those with no messages keep their order.
    g_ptr_array_sort (direct, chat_newer_first);
    for (guint i = 0; i < ordered->len; i++)
        if (chat_direct (g_ptr_array_index (ordered, i)))
            ordered->pdata[i] = g_ptr_array_index (direct, next++);
    return ordered;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_tree_add (mctree_node_t *root, const GPtrArray *all, char **pinned)
{
    const char *team = chat_only_team (all);
    g_autoptr (GPtrArray) channels = chat_tree_order (all);

    for (guint i = 0; i < channels->len; i++)
    {
        channel_t *c = g_ptr_array_index (channels, i);
        mctree_node_t *parent = root;
        const char *category;
        mctree_node_t *node;

        if (g_strv_contains ((const char *const *) pinned, chat_channel_key (c)))
            continue;
        if (chat_direct (c))
            category = "Direct Messages";
        else if (c->type == 'P')
            category = "Private Channels";
        else
            category = "Public Channels";

        if (c->team_id != NULL && team == NULL)
            parent = chat_tree_branch (parent, c->team_id, c->team);
        parent = chat_tree_branch (parent, category, NULL);
        node = mctree_model_add_node (chat.tree, parent, MCTREE_NODE_SCALAR,
                                      chat_channel_key (c), NULL);
        mctree_node_set_data (node, c, NULL);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* The branches closed before stay closed. */
static void
chat_tree_keep_closed (const mctree_model_t *before, mctree_node_t *node)
{
    g_autofree char *path = mctree_node_path (node);
    const mctree_node_t *old = mctree_model_find_path (before, path);

    if (old != NULL && mctree_node_expandable (old) && !old->expanded)
        node->expanded = FALSE;
    for (guint i = 0; i < mctree_node_child_count (node); i++)
        chat_tree_keep_closed (before, g_ptr_array_index (node->children, i));
}

/* --------------------------------------------------------------------------------------------- */

mctree_node_t *
chat_tree_find (mctree_node_t *node, const channel_t *channel)
{
    mctree_node_t *found = channel != NULL && node->data == channel ? node : NULL;

    for (guint i = 0; found == NULL && i < mctree_node_child_count (node); i++)
        found = chat_tree_find (g_ptr_array_index (node->children, i), channel);
    return found;
}

/* --------------------------------------------------------------------------------------------- */

/* Whether the direct messages are still the newest first. A message moves one up. */
gboolean
chat_tree_in_order (const mctree_node_t *node)
{
    const gboolean direct = node->data == NULL && g_strcmp0 (node->key, "Direct Messages") == 0;

    for (guint i = 0; i < mctree_node_child_count (node); i++)
    {
        const mctree_node_t *child = g_ptr_array_index (node->children, i);

        if (direct && i > 0
            && chat_newer_first (&((const mctree_node_t *) g_ptr_array_index (node->children, i - 1))->data,
                                 &child->data) > 0)
            return FALSE;
        if (child->data == NULL && !chat_tree_in_order (child))
            return FALSE;
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

void
chat_tree_build (void)
{
    mctree_model_t *before = chat.tree;
    const mctree_node_t *current = before != NULL ? chat_tree_current () : NULL;
    // On a channel the cursor goes where the channel is.
    g_autofree char *path =
        current != NULL && current->data == NULL ? mctree_node_path (current) : NULL;
    g_auto (GStrv) pinned = chat_pinned ();
    mctree_node_t *selected = NULL;

    chat.tree = mctree_model_new (MCTREE_DEFAULT_SCALAR_PREVIEW_LIMIT);
    mctree_node_expand (chat.tree,
                        mctree_model_add_node (chat.tree, NULL, MCTREE_NODE_ROOT, NULL, NULL));

    if (!chat_many_servers ())
    {
        chat_tree_add_threads (chat.tree->root,
                               chat.servers->len != 0 ? g_ptr_array_index (chat.servers, 0) : NULL);
        chat_tree_add_scheduled (chat.tree->root,
                                 chat.servers->len != 0 ? g_ptr_array_index (chat.servers, 0) : NULL);
    }
    chat_tree_add_pinned (pinned);
    chat.team = NULL;
    if (chat.servers->len == 0)
        chat_tree_add (chat.tree->root, chat.channels, pinned);
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);
        const GPtrArray *channels = server->listed ? mm_session_channels (server->session) : NULL;
        mctree_node_t *root = chat.tree->root;

        if (chat_many_servers ())
        {
            root = chat_tree_branch (root, server->host, server->name);
            chat_tree_add_threads (root, server);
            chat_tree_add_scheduled (root, server);
        }
        else if (channels != NULL)
            chat.team = chat_only_team (channels);
        if (channels != NULL)
            chat_tree_add (root, channels, pinned);
    }

    if (before != NULL)
        chat_tree_keep_closed (before, chat.tree->root);
    if (path != NULL)
        selected = mctree_model_find_path (chat.tree, path);
    if (selected == NULL)
        selected = chat_tree_find (chat.tree->root, chat.channel);
    chat_tree_refresh (selected);
    mctree_model_free (before);
}

/* --------------------------------------------------------------------------------------------- */

cb_ret_t
chat_tree_turn (gboolean expand)
{
    mctree_node_t *node = chat_tree_current ();

    if (node == NULL)
        return MSG_NOT_HANDLED;
    if (!expand && (!node->expanded || !mctree_node_expandable (node))
        && node->parent != chat.tree->root)
        node = node->parent;
    if (mctree_node_expandable (node))
    {
        if (expand)
            mctree_node_expand (chat.tree, node);
        else
            node->expanded = FALSE;
        chat_tree_refresh (node);
    }
    return MSG_HANDLED;
}

/* --------------------------------------------------------------------------------------------- */

/* The channels under a node, in the order of the tree */
void
chat_tree_collect (mctree_node_t *node, gboolean expand, GPtrArray *nodes)
{
    if (node->data != NULL)
        g_ptr_array_add (nodes, node);
    else if (expand)
        mctree_node_expand (chat.tree, node);
    for (guint i = 0; i < mctree_node_child_count (node); i++)
        chat_tree_collect (g_ptr_array_index (node->children, i), expand, nodes);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_find_channel (void)
{
    g_autoptr (GPtrArray) nodes = g_ptr_array_new ();

    if (!widget_get_state (WIDGET (chat.list), WST_VISIBLE) || listbox_is_empty (chat.list))
        return;

    chat_tree_collect (chat.tree->root, TRUE, nodes);
    chat_tree_refresh (chat_tree_current ());
    chat.list->quick_search = TRUE;
    chat.list->fuzzy_search = TRUE;
    widget_select (WIDGET (chat.list));
    send_message (chat.list, NULL, MSG_ACTION, CK_Search, NULL);
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

void
chat_find_cancel (void)
{
    g_autoptr (GPtrArray) nodes = g_ptr_array_new ();

    listbox_search_stop (chat.list);
    chat_tree_collect (chat.tree->root, FALSE, nodes);
    for (guint i = 0; i < nodes->len; i++)
    {
        const mctree_node_t *node = g_ptr_array_index (nodes, i);

        if (node->data == chat.channel)
            chat_tree_refresh (node);
    }
    widget_select (chat.showing_md ? WIDGET (chat.preview) : WIDGET (chat.area));
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

void
chat_open_node (mctree_node_t *node)
{
    for (mctree_node_t *parent = node->parent; parent != NULL; parent = parent->parent)
        mctree_node_expand (chat.tree, parent);
    if (node->data != chat.channel || chat.showing_threads)
        chat_select_channel (node->data);
    chat_tree_refresh (node);
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

void
chat_next_unread (void)
{
    g_autoptr (GPtrArray) nodes = g_ptr_array_new ();
    guint current = 0;

    chat_tree_collect (chat.tree->root, FALSE, nodes);
    for (guint i = 0; i < nodes->len; i++)
        if (((mctree_node_t *) g_ptr_array_index (nodes, i))->data == chat.channel)
            current = i;

    // What is written to the user first, as the title of the window counts it: a conversation with
    // people, a mention; then any message not read
    for (int pass = 0; pass < 2; pass++)
        for (guint i = 1; i < nodes->len; i++)
        {
            mctree_node_t *node = g_ptr_array_index (nodes, (current + i) % nodes->len);
            channel_t *channel = node->data;

            if (pass == 0 ? chat_personal_count (channel) > 0 : channel->unread > 0 || channel->mentions > 0)
            {
                chat_open_node (node);
                return;
            }
        }
    message (0, _ ("Next unread"), "%s", _ ("There are no unread messages."));
}

/* --------------------------------------------------------------------------------------------- */

void
chat_pin (void)
{
    g_auto (GStrv) pinned = chat_pinned ();
    g_autoptr (GPtrArray) keys = g_ptr_array_new ();
    const char *key;
    gboolean was = FALSE;

    if (chat.channel == NULL)
        return;
    key = chat_channel_key (chat.channel);
    for (char **each = pinned; *each != NULL; each++)
        if (strcmp (*each, key) == 0)
            was = TRUE;
        else
            g_ptr_array_add (keys, *each);
    if (!was)
        g_ptr_array_add (keys, (char *) key);

    if (keys->len != 0)
        mc_config_set_string_list (mc_global.main_config, CONFIG_APP_SECTION, "pinned",
                                   (const char *const *) keys->pdata, keys->len);
    else
        (void) mc_config_del_key (mc_global.main_config, CONFIG_APP_SECTION, "pinned");
    chat_save_config ();
    chat_tree_build ();
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_tree_toggle (mctree_node_t *node)
{
    if (node == NULL || !mctree_node_expandable (node))
        return FALSE;

    if (node->expanded)
        node->expanded = FALSE;
    else
        mctree_node_expand (chat.tree, node);
    chat_tree_refresh (node);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

lcback_ret_t
chat_channel_action (WListbox *list)
{
    (void) list;
    const chat_server_t *server = NULL;

    if (chat_tree_is_scheduled (chat_tree_current (), &server))
        chat_scheduled_window (server);
    else if (chat_tree_is_threads (chat_tree_current (), NULL))
        widget_select (WIDGET (chat.threads));
    else if (!chat_tree_toggle (chat_tree_current ()))
        widget_select (WIDGET (chat.area));
    return LISTBOX_CONT;
}

/* --------------------------------------------------------------------------------------------- */

void
chat_tree_mouse (Widget *w, mouse_msg_t msg, mouse_event_t *event)
{
    if (msg == MSG_MOUSE_SCROLL_UP || msg == MSG_MOUSE_SCROLL_DOWN)
    {
        WListbox *list = LISTBOX (w);

        listbox_scroll_to (list, list->top + (msg == MSG_MOUSE_SCROLL_UP ? -3 : 3));
        return;
    }

    if (msg == MSG_MOUSE_CLICK && (event->buttons & GPM_B_LEFT) != 0
        && event->x >= 0 && event->x < w->rect.cols && event->y >= 0 && event->y < w->rect.lines)
    {
        WListbox *list = LISTBOX (w);
        const WLEntry *entry = listbox_get_nth_entry (list, list->top + event->y);
        if (entry != NULL && chat_tree_toggle (entry->data))
            return;
    }
    chat.list_mouse (w, msg, event);
}

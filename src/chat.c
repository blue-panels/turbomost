/* turbomost: a Mattermost client on the widgets of bluerig.  GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <stdint.h>
#ifdef HAVE_SYS_TIMERFD_H
#include <sys/timerfd.h>
#endif
#include <unistd.h>

#include "lib/global.h"
#include "lib/event.h"
#include "lib/mcconfig.h"
#include "lib/mctree/mctree-model.h"
#include "lib/skin.h"
#include "lib/strutil.h"
#include "lib/tty/key.h"
#include "lib/tty/tty.h"
#include "lib/widget.h"
#include "lib/widget/filechooser.h"
#include "lib/widget/textarea.h"

#include "attachment.h"
#include "browser.h"
#include "chat.h"
#include "chat-menu.h"
#include "emoji-picker.h"
#include "feed.h"
#include "files-table.h"
#include "fuzzy.h"
#include "keymap.h"
#include "login.h"
#include "mm-session.h"
#include "notifier.h"
#include "notify-window.h"
#include "pick-window.h"
#include "picture-window.h"
#include "search-window.h"
#include "servers.h"
#include "skin-color.h"
#include "skin-picker.h"
#include "sound.h"
#include "tray.h"

#define LIST_COLS  24
#define AREA_LINES 3
#define CHANNEL_LOAD_DELAY_MS 250
#define SOUND_SECTION "sounds"   // of the settings: the sounds of the channels
#define NOTIFY_SECTION "notify"  // of the settings: the rules of the channels
#define FILES_PAGES 10  // of history to look for files through at once

typedef enum
{
    CHAT_RESIZE_NONE,
    CHAT_RESIZE_COMPOSER,
    CHAT_RESIZE_TREE,
} chat_resize_t;

typedef struct
{
    char *id;
    char *text;
} chat_edit_t;

typedef struct
{
    char *host;
    char *name;        // the host with no "https://"
    mm_session_t *session;
    gboolean listed;   // its channels are in the tree
    guint version;     // of the channels in the tree
    gboolean online;
} chat_server_t;

static struct
{
    WDialog *dlg;
    WMenuBar *menu;
    WButtonBar *keybar;
    WListbox *list;
    widget_mouse_cb_fn list_mouse;
    dlg_colors_t tree_colors;
    int channel_timer;
    int composer_lines;
    int tree_width;
    int resize_start;
    int resize_size;
    chat_resize_t resize;
    WFeed *feed;
    WFeed *thread_feed;
    gboolean thread_active;
    gboolean split_thread;
    WTextArea *area;
    WFeed *preview;
    WButton *emoji_button;
    WButton *md_button;
    dlg_colors_t button_colors;
    int title_color;
    gboolean showing_md;
    gboolean showing_log;
    WTabset *tabs;
    WTable *files;
    widget_mouse_cb_fn files_mouse;
    gboolean showing_files;
    int files_pages;
    GPtrArray *found;  // mm_found_t of the demo
    char *open_path;   // a file to be opened when it comes
    const char *notice; // to be shown when the dialog is idle
    mm_session_t *pick; // where a channel or a person is looked for
    gboolean pick_people;
    char *show_path;   // a picture to be shown when the dialog is idle
    char *goto_id;     // a post to select when its thread is loaded
    char *edit_id;
    char *edit_draft;
    char *saving_id;
    GHashTable *attached; // Of each composer: GPtrArray of post_file_t.
    GHashTable *edits; // Unfinished edits of the inactive composers.
    GPtrArray *channels;
    GPtrArray *servers;       // chat_server_t, none in the demo
    mm_session_t *session;    // of the channel shown
    mm_session_t *log;        // whose connection log is shown, NULL for that of the channel
    GPtrArray *merged;        // mm_found_t of all servers
    const char *connection_error;
    mctree_model_t *tree;
    const char *team;  // the only team, named on the frame and not in the tree
    channel_t *channel;
    char *thread_id;
    GHashTable *thread_drafts;
    char *glyph_closed;
    char *glyph_open;
    char *glyph_direct;
    char *glyph_group;
    char *glyph_public;
    char *glyph_private;
    char *glyph_file;
} chat;

/* --------------------------------------------------------------------------------------------- */

static void chat_layout (void);
static void chat_servers_changed (void);
static void chat_open_node (mctree_node_t *node);
static void chat_go_to_post (const char *id, const char *root_id);
static char *chat_get_sound (void);
static void chat_show_files (gboolean show);
static void chat_files_update (void);
static void chat_files_older (void);
static void chat_toggle_log (void);
static const char *chat_composer_key (void);
static void chat_leave_deleted_thread (void);
static lcback_ret_t chat_channel_action (WListbox *list);

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_many_servers (void)
{
    return chat.servers->len > 1;
}

/* --------------------------------------------------------------------------------------------- */

static chat_server_t *
chat_server_of_session (const mm_session_t *session)
{
    for (guint i = 0; session != NULL && i < chat.servers->len; i++)
    {
        chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (server->session == session)
            return server;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

static mm_session_t *
chat_session_of_channel (const channel_t *channel)
{
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (server->session != NULL
            && g_ptr_array_find ((GPtrArray *) mm_session_channels (server->session), channel, NULL))
            return server->session;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

static mm_session_t *
chat_log_session (void)
{
    return chat.showing_log && chat.log != NULL ? chat.log : chat.session;
}

/* --------------------------------------------------------------------------------------------- */

static WFeed *
chat_active_feed (void)
{
    return chat.thread_active ? chat.thread_feed : chat.feed;
}

/* --------------------------------------------------------------------------------------------- */

static channel_t *
channel_add (const char *name)
{
    channel_t *c = channel_new (name);
    g_ptr_array_add (chat.channels, c);
    return c;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_demo (void)
{
    const gint64 now = g_get_real_time () / 1000;
    channel_t *c;
    int i;

    c = channel_add ("# general");
    for (i = 0; i < 12; i++)
    {
        char *s = g_strdup_printf ("Старое сообщение %d, чтобы было что прокручивать.", i + 1);

        g_ptr_array_add (c->posts, post_new (now - 86400000 + i * 400000, i % 3 ? "anna" : "boris", s));
        g_free (s);
    }
    g_ptr_array_add (c->posts, post_new (now - 900000, "anna", "Всем привет!"));
    g_ptr_array_add (
        c->posts,
        post_new (now - 880000, "anna",
                  "Длинное сообщение проверяет перенос по словам: оно не помещается в одну строку "
                  "ленты и должно аккуратно продолжиться на следующей, не разрывая слова."));
    g_ptr_array_add (c->posts,
                     post_new (now - 400000, "boris", "make -j8\nninja: build stopped\n日本語 тоже"));

    c = channel_add ("# dev");
    g_ptr_array_add (c->posts, post_new (now - 3000000, "boris", "Кто сломал сборку?"));
    channel_add ("@ anna");

    for (guint j = 0; j < chat.channels->len; j++)
    {
        const channel_t *channel = g_ptr_array_index (chat.channels, j);

        for (guint k = 0; k < channel->posts->len; k++)
        {
            post_t *post = g_ptr_array_index (channel->posts, k);

            post->id = g_uuid_string_random ();
        }
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_edit_free (gpointer data)
{
    chat_edit_t *edit = data;

    g_free (edit->id);
    g_free (edit->text);
    g_free (edit);
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_edit_has_id (gpointer key, gpointer value, gpointer id)
{
    (void) key;
    return g_strcmp0 (((const chat_edit_t *) value)->id, id) == 0;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_saving_edit (void)
{
    return chat.edit_id != NULL && g_strcmp0 (chat.edit_id, chat.saving_id) == 0;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_leave_edit (void)
{
    g_clear_pointer (&chat.edit_id, g_free);
    g_clear_pointer (&chat.edit_draft, g_free);
    textarea_set_read_only (chat.area, FALSE);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_finish_edit (void)
{
    g_autofree char *draft = g_steal_pointer (&chat.edit_draft);

    chat_leave_edit ();
    textarea_set_text (chat.area, draft);
    textarea_move_end (chat.area);
    chat_layout ();
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_own_post (const post_t *post)
{
    return post->id != NULL && !post->deleted && post->delivery == POST_DELIVERED
        && (chat.session != NULL ? mm_session_owns_post (chat.session, post)
                                 : g_strcmp0 (post->user_id, g_get_user_name ()) == 0);
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_can_edit (const post_t *post)
{
    return chat_own_post (post)
        && g_strcmp0 (post->root_id, chat.thread_active ? chat.thread_id : NULL) == 0;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_begin_edit (const post_t *selected, gboolean require_empty)
{
    const post_t *latest = selected;
    g_autofree char *text = textarea_get_text (chat.area);

    if ((require_empty && *text != '\0') || chat.channel == NULL
        || chat.edit_id != NULL || chat.saving_id != NULL)
        return FALSE;

    if (selected != NULL && !chat_can_edit (selected))
    {
        message (0, _("Edit message"), "%s", _("You can only edit your own sent messages."));
        return FALSE;
    }

    if (latest == NULL)
        for (guint i = chat.channel->posts->len; i > 0; i--)
        {
            const post_t *post = g_ptr_array_index (chat.channel->posts, i - 1);

            if (chat_can_edit (post) && (latest == NULL || post->time_ms > latest->time_ms))
                latest = post;
        }
    if (latest == NULL)
        return FALSE;

    chat.edit_id = g_strdup (latest->id);
    chat.edit_draft = g_steal_pointer (&text);
    textarea_set_text (chat.area, latest->text);
    textarea_move_end (chat.area);
    chat_layout ();
    widget_draw (WIDGET (chat.dlg));
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_save_edit (const char *text)
{
    if (chat.saving_id != NULL)
        return;
    if (chat.session != NULL)
    {
        chat.saving_id = g_strdup (chat.edit_id);
        textarea_set_read_only (chat.area, TRUE);
        if (!mm_session_edit (chat.session, chat.channel, chat.edit_id, text))
        {
            g_clear_pointer (&chat.saving_id, g_free);
            textarea_set_read_only (chat.area, FALSE);
        }
        widget_draw (WIDGET (chat.dlg));
        return;
    }

    for (guint i = 0; i < chat.channel->posts->len; i++)
    {
        post_t *post = g_ptr_array_index (chat.channel->posts, i);

        if (g_strcmp0 (post->id, chat.edit_id) == 0)
        {
            g_free (post->text);
            post->text = g_strdup (text);
            break;
        }
    }
    feed_changed (chat_active_feed ());
    chat_finish_edit ();
}

/* --------------------------------------------------------------------------------------------- */

/* The files of the message being written, NULL for none */
static GPtrArray *
chat_attached (void)
{
    const char *key = chat_composer_key ();

    return key != NULL ? g_hash_table_lookup (chat.attached, key) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_send (void)
{
    g_autofree char *text = g_strchomp (textarea_get_text (chat.area));
    GPtrArray *files = chat.edit_id == NULL ? chat_attached () : NULL;

    if ((*text != '\0' || files != NULL) && chat.channel != NULL)
    {
        if (chat.edit_id != NULL)
        {
            chat_save_edit (text);
            return;
        }
        if (chat.session != NULL)
        {
            if (!chat.channel->loaded
                || !mm_session_send_files (chat.session, chat.channel, text,
                                           chat.thread_active ? chat.thread_id : NULL, files))
                return;
        }
        else
        {
            post_t *post = post_new (g_get_real_time () / 1000, g_get_user_name (), text);

            post->id = g_uuid_string_random ();
            post->user_id = g_strdup (g_get_user_name ());
            post->root_id = chat.thread_active ? g_strdup (chat.thread_id) : NULL;
            post->files = files != NULL ? g_ptr_array_ref (files) : NULL;
            for (guint i = 0; files != NULL && i < files->len; i++)
                ((post_file_t *) g_ptr_array_index (files, i))->id = g_strdelimit (g_uuid_string_random (), "-", '0');
            g_ptr_array_add (chat.channel->posts, post);
        }
        if (files != NULL)
            g_hash_table_remove (chat.attached, chat_composer_key ());
        if (!chat.thread_active)
            chat_show_files (FALSE);
        chat_files_update ();
        textarea_set_text (chat.area, "");
        chat_layout ();
        feed_changed (chat.feed);
        if (chat.thread_id != NULL)
            feed_changed (chat.thread_feed);
        (void) send_message (chat_active_feed (), NULL, MSG_ACTION, CK_Bottom, NULL);
        widget_draw (WIDGET (chat.dlg));
    }
}

/* --------------------------------------------------------------------------------------------- */

static mctree_node_t *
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
    return unread > 0 ? g_strdup_printf (" [%" G_GINT64_FORMAT "]", unread) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_tree_refresh (const mctree_node_t *selected)
{
    GArray *rows = mctree_model_build_visible_rows (chat.tree);
    int current = 0;
    const int previous_top = chat.list->top;
    const gboolean same_selection = selected == chat_tree_current ();
    g_autofree char *search = chat.list->search != NULL ? g_strdup (chat.list->search->str) : NULL;
    guint i;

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

        label = g_strdup_printf ("%*s%s%s%s%s", row->depth, "", marker,
                                 *marker != '\0' ? " " : "", name, badge != NULL ? badge : "");

        listbox_add_item_take (chat.list, LISTBOX_APPEND_AT_END, 0, label, node, FALSE);
        listbox_set_emphasis (chat.list, (int) i, node->data == NULL);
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
static GPtrArray *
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

static void
chat_tree_add (mctree_node_t *root, const GPtrArray *channels, char **pinned)
{
    const char *team = chat_only_team (channels);

    for (guint i = 0; i < channels->len; i++)
    {
        channel_t *c = g_ptr_array_index ((GPtrArray *) channels, i);
        mctree_node_t *parent = root;
        const char *category;
        mctree_node_t *node;

        if (g_strv_contains ((const char *const *) pinned, chat_channel_key (c)))
            continue;
        if (c->type == 'D' || c->type == 'G' || (c->id == NULL && c->name[0] == '@'))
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

static mctree_node_t *
chat_tree_find (mctree_node_t *node, const channel_t *channel)
{
    mctree_node_t *found = channel != NULL && node->data == channel ? node : NULL;

    for (guint i = 0; found == NULL && i < mctree_node_child_count (node); i++)
        found = chat_tree_find (g_ptr_array_index (node->children, i), channel);
    return found;
}

/* --------------------------------------------------------------------------------------------- */

static void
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
            root = chat_tree_branch (root, server->host, server->name);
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

static gboolean
chat_showing_trace (void)
{
    return chat.session != NULL
        && (chat.showing_log || chat.channel == NULL || !chat.channel->loaded);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_show_feed (void)
{
    feed_set_posts (chat.feed, chat_showing_trace () ? mm_session_trace (chat_log_session ())
                                 : chat.channel != NULL ? chat.channel->posts : NULL);
}

/* --------------------------------------------------------------------------------------------- */

static int
chat_load_channel (int fd, void *data)
{
    uint64_t expirations;

    (void) data;
    if (read (fd, &expirations, sizeof (expirations)) != sizeof (expirations))
        return 0;

    if (chat.session != NULL)
        mm_session_select (chat.session, chat.channel);
    return 1;
}

/* --------------------------------------------------------------------------------------------- */

static const char *
chat_composer_key (void)
{
    if (chat.thread_active)
        return chat.thread_id;
    if (chat.channel == NULL)
        return NULL;
    return chat.channel->id != NULL ? chat.channel->id : chat.channel->name;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_save_draft (void)
{
    const char *key = chat_composer_key ();
    g_autofree char *draft = chat.edit_id != NULL ? g_strdup (chat.edit_draft)
                                                 : textarea_get_text (chat.area);

    if (chat.edit_id != NULL && key != NULL)
    {
        chat_edit_t *edit = g_new0 (chat_edit_t, 1);

        edit->id = g_strdup (chat.edit_id);
        edit->text = textarea_get_text (chat.area);
        g_hash_table_replace (chat.edits, g_strdup (key), edit);
    }

    if (chat.thread_active)
        g_hash_table_replace (chat.thread_drafts, g_strdup (chat.thread_id), g_steal_pointer (&draft));
    else if (chat.channel != NULL)
    {
        g_free (chat.channel->draft);
        chat.channel->draft = g_steal_pointer (&draft);
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_restore_draft (void)
{
    const char *key = chat_composer_key ();
    const chat_edit_t *edit = key != NULL ? g_hash_table_lookup (chat.edits, key) : NULL;

    chat_leave_edit ();
    textarea_set_text (chat.area,
                       chat.thread_active ? g_hash_table_lookup (chat.thread_drafts, chat.thread_id)
                              : chat.channel != NULL ? chat.channel->draft : NULL);
    if (edit != NULL)
    {
        chat.edit_id = g_strdup (edit->id);
        chat.edit_draft = textarea_get_text (chat.area);
        textarea_set_text (chat.area, edit->text);
        textarea_move_end (chat.area);
        textarea_set_read_only (chat.area, chat_saving_edit ());
        g_hash_table_remove (chat.edits, key);
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_focus_composer (gboolean thread)
{
    chat.thread_active = thread;
    chat.showing_md = FALSE;
    chat_restore_draft ();
    chat_layout ();
    widget_select (WIDGET (chat.area));
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_set_thread (const char *root_id)
{
    chat_save_draft ();
    g_free (chat.thread_id);
    chat.thread_id = g_strdup (root_id);
    feed_set_thread (chat.thread_feed, chat.thread_id);
    feed_set_posts (chat.thread_feed, root_id != NULL ? chat.channel->posts : NULL);
    chat_focus_composer (root_id != NULL);
    if (chat.session != NULL && root_id != NULL)
        mm_session_thread (chat.session, chat.channel, root_id);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_open_thread (const post_t *post)
{
    if (chat.channel != NULL && !chat_showing_trace ()
        && post != NULL && post->id != NULL && !post->deleted)
    {
        if (g_strcmp0 (chat.thread_id, post->id) != 0)
            chat_set_thread (post->id);
        else if (!chat.thread_active)
        {
            chat_save_draft ();
            chat_focus_composer (TRUE);
        }
        else
            widget_select (WIDGET (chat.area));
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_select_channel (channel_t *channel)
{
    chat_save_draft ();
    g_clear_pointer (&chat.goto_id, g_free);
    chat.showing_md = FALSE;
    if (chat.thread_id != NULL)
    {
        g_clear_pointer (&chat.thread_id, g_free);
        chat.thread_active = FALSE;
        feed_set_posts (chat.thread_feed, NULL);
        feed_set_thread (chat.thread_feed, NULL);
        chat_layout ();
    }
    chat.channel = channel;
    if (channel != NULL && chat.servers->len != 0)
    {
        mm_session_t *session = chat_session_of_channel (channel);

        // What comes to the channel left is unread.
        if (session != chat.session && chat.session != NULL)
            mm_session_select (chat.session, NULL);
        chat.session = session;
    }
    chat.showing_log = FALSE;
    chat.showing_files = FALSE;
    tabset_set_current (chat.tabs, 0);
    chat_files_update ();
    chat_show_feed ();
    chat_restore_draft ();
    chat_layout ();
    if (chat.session != NULL)
    {
#ifdef HAVE_SYS_TIMERFD_H
        const struct itimerspec delay = { .it_value = { .tv_nsec = CHANNEL_LOAD_DELAY_MS * 1000000L } };

        if (chat.channel_timer >= 0 && timerfd_settime (chat.channel_timer, 0, &delay, NULL) == 0)
            mm_session_select (chat.session, NULL);
        else
#endif
            // A system with no such timer loads each channel the tree passes.
            mm_session_select (chat.session, channel);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* The names of the rules in the settings */
static const char *const notify_names[] = { "default", "all", "mentions", "none" };

static notify_t
chat_notify_rule (const char *section, const char *key)
{
    // Getting a value that is not there would write it.
    g_autofree char *name = mc_config_has_param (mc_global.main_config, section, key)
        ? mc_config_get_string (mc_global.main_config, section, key, "") : NULL;

    for (guint i = 0; name != NULL && i < G_N_ELEMENTS (notify_names); i++)
        if (strcmp (name, notify_names[i]) == 0)
            return (notify_t) i;
    return NOTIFY_DEFAULT;
}

/* --------------------------------------------------------------------------------------------- */

/* The rule of the conversations that have none: only the mentions, until told otherwise */
static notify_t
chat_common_rule (void)
{
    // Once there was a switch for all of them.
    if (mc_config_has_param (mc_global.main_config, CONFIG_APP_SECTION, "notifications")
        && !mc_config_get_bool (mc_global.main_config, CONFIG_APP_SECTION, "notifications", TRUE))
        return NOTIFY_NONE;
    return mc_config_has_param (mc_global.main_config, CONFIG_APP_SECTION, "notify")
        ? chat_notify_rule (CONFIG_APP_SECTION, "notify") : NOTIFY_MENTIONS;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_set_notify_rule (const char *section, const char *key, notify_t rule)
{
    if (rule == NOTIFY_DEFAULT)
        (void) mc_config_del_key (mc_global.main_config, section, key);
    else
        mc_config_set_string (mc_global.main_config, section, key, notify_names[rule]);
}

/* --------------------------------------------------------------------------------------------- */

/* The sound of a channel, NULL for that of all */
static char *
chat_own_sound (const char *id)
{
    return id != NULL && mc_config_has_param (mc_global.main_config, SOUND_SECTION, id)
        ? mc_config_get_string (mc_global.main_config, SOUND_SECTION, id, "") : NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* The list of the channels changed. */
static void
chat_update_channels (chat_server_t *server)
{
    const GPtrArray *channels = mm_session_channels (server->session);

    server->version = mm_session_version (server->session);
    for (guint i = 0; i < channels->len; i++)
    {
        channel_t *channel = g_ptr_array_index ((GPtrArray *) channels, i);

        channel->notify = chat_notify_rule (NOTIFY_SECTION, channel->id);
        g_free (channel->sound);
        channel->sound = chat_own_sound (channel->id);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* The icon in the panel tells of what notifies. */
static void
chat_show_unread (void)
{
    gboolean unread = FALSE;

    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);
        const GPtrArray *channels = server->listed ? mm_session_channels (server->session) : NULL;

        for (guint j = 0; channels != NULL && j < channels->len; j++)
        {
            const channel_t *channel = g_ptr_array_index ((GPtrArray *) channels, j);

            unread |= channel->unread > 0
                && mm_session_notifies (server->session, channel, NULL, channel->mentions > 0);
        }
    }
    notifier_set_unread (unread);
}

/* --------------------------------------------------------------------------------------------- */

/* A notification or the icon in the panel was clicked: go to the conversation. The key is the IDs of the channel and, for a
   reply, of the post and the thread. */
static void
chat_notice_clicked (const char *key)
{
    g_auto (GStrv) ids = g_strsplit (key, " ", 3);
    g_autoptr (GPtrArray) all = g_ptr_array_new ();

    if (strcmp (key, TRAY_QUIT) == 0)
    {
        chat.dlg->ret_value = B_CANCEL;
        dlg_close (chat.dlg);
        return;
    }
    notifier_raise_window ();
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);
        const GPtrArray *channels = server->listed ? mm_session_channels (server->session) : NULL;

        for (guint j = 0; channels != NULL && j < channels->len; j++)
            g_ptr_array_add (all, g_ptr_array_index ((GPtrArray *) channels, j));
    }
    for (guint i = 0; i < all->len; i++)
    {
        const channel_t *channel = g_ptr_array_index (all, i);
        mctree_node_t *node;

        if (strcmp (channel->id, ids[0]) != 0
            || (node = chat_tree_find (chat.tree->root, channel)) == NULL)
            continue;
        chat_open_node (node);
        if (ids[1] != NULL && ids[2] != NULL)
            chat_go_to_post (ids[1], ids[2]);
        else
        {
            // The log, the files and a thread would hide the messages.
            chat_show_files (FALSE);
            if (chat.showing_log)
                chat_toggle_log ();
            if (chat.thread_id != NULL)
                chat_set_thread (NULL);
            widget_select (WIDGET (chat.area));
        }
        break;
    }
    do_refresh ();
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_notice (const channel_t *channel, const mm_notice_t *notice)
{
    g_autofree char *common = chat_get_sound ();
    g_autofree char *key = notice->post_id != NULL && notice->root_id != NULL
        ? g_strdup_printf ("%s %s %s", channel->id, notice->post_id, notice->root_id)
        : g_strdup (channel->id);
    // Not every desktop plays the sound it is asked for.
    const gboolean played = sound_play (channel->sound != NULL ? channel->sound : common, NULL);

    notifier_show (key, notice->title, notice->body, played);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_session_event (mm_event_t event, channel_t *channel, void *data)
{
    chat_server_t *server = data;

    // A configuration error can be reported synchronously during session creation.
    if (server->session == NULL)
        return;

    if (server->online != mm_session_online (server->session))
    {
        server->online = !server->online;
        chat_tree_refresh (chat_tree_current ());
    }

    if (event == MM_EDITED || event == MM_EDIT_FAILED)
    {
        const gboolean current = chat_saving_edit ();
        g_autofree char *id = g_steal_pointer (&chat.saving_id);

        if (current)
        {
            textarea_set_read_only (chat.area, FALSE);
            if (event == MM_EDITED)
                chat_finish_edit ();
        }
        else if (event == MM_EDITED)
            g_hash_table_foreach_remove (chat.edits, chat_edit_has_id, id);
    }

    if (event == MM_TRACE && chat_showing_trace () && server->session == chat_log_session ())
        feed_changed (chat.feed);
    else if (event == MM_CHANNELS)
    {
        const GPtrArray *channels = mm_session_channels (server->session);
        const gboolean gone = chat.channel != NULL && chat.channel->gone;
        const gboolean changed = server->version != mm_session_version (server->session);

        server->listed = channels->len != 0;
        if (changed)
            chat_update_channels (server);
        if ((chat.channel == NULL || gone) && channels->len != 0)
            chat_select_channel (g_ptr_array_index ((GPtrArray *) channels, 0));
        else if (gone)
            chat_select_channel (NULL);
        if (gone)
            chat_servers_changed ();
        else if (changed)
            chat_tree_build ();
        else
            chat_tree_refresh (chat_tree_current ());
    }
    else if (event == MM_OPENED)
    {
        mctree_node_t *node;

        if (server->version != mm_session_version (server->session))
        {
            server->listed = TRUE;
            chat_update_channels (server);
            chat_tree_build ();
        }
        node = chat_tree_find (chat.tree->root, channel);
        if (node != NULL)
        {
            chat_open_node (node);
            widget_select (WIDGET (chat.area));
        }
    }
    else if (channel != NULL && channel == chat.channel)
    {
        if (event == MM_HISTORY)
            chat_show_feed ();
        else if (event == MM_OLDER_HISTORY)
            feed_history_changed (chat.feed);
        else if (event == MM_POST || event == MM_EDITED)
            feed_changed (chat.feed);
        if (chat.thread_id != NULL)
            feed_changed (chat.thread_feed);
        chat_leave_deleted_thread ();
        chat_files_update ();
        if (event == MM_OLDER_HISTORY)
            chat_files_older ();
        if (chat.goto_id != NULL && feed_show_post (chat.thread_feed, chat.goto_id))
            g_clear_pointer (&chat.goto_id, g_free);
    }
    if (event == MM_CHANNEL_FAILED)
    {
        // Not from here, as with the files below.
        chat.notice = _ ("The server did not allow it, or there is no connection.");
        widget_idle (WIDGET (chat.dlg), TRUE);
    }
    if (event == MM_NOTICE)
        chat_notice (channel, mm_session_notice (server->session));
    if (event == MM_CHOICES)
        pick_window_update ();
    if (event == MM_FOUND)
        search_window_update ();
    if (event == MM_FILE)
    {
        g_autofree char *cache = g_build_filename (mc_config_get_cache_path (), "files", NULL);
        const char *path = mm_session_downloaded (server->session);

        // What was saved elsewhere is not to be opened.
        if (g_str_has_prefix (path, cache)
            && !(attachment_viewable_file (path) && picture_window_arrived (path))
            && g_strcmp0 (path, chat.open_path) == 0)
        {
            // Not from here: a window would run inside the answer of the network.
            g_free (chat.show_path);
            chat.show_path = g_strdup (path);
            widget_idle (WIDGET (chat.dlg), TRUE);
        }
    }
    if (event == MM_CHANNELS)
        chat_show_unread ();
    // Not the chat alone: a window may be open over it.
    do_refresh ();
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_has_keybar (const WRect *r)
{
    return r->cols >= BUTTONBAR_LABELS_NUM * 7 && r->lines >= 5;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_has_frames (void)
{
    const WRect *r = &WIDGET (chat.dlg)->rect;
    const int lines = r->lines - chat_has_keybar (r);

    return r->cols >= 36 && lines >= 10;
}

/* --------------------------------------------------------------------------------------------- */

/* The status stands at the right of the menu bar, and over it when it is long. */
static void
chat_status (void)
{
    const WRect *r = &WIDGET (chat.dlg)->rect;
    const char *status = chat.session != NULL ? mm_session_status (chat.session)
        : chat.connection_error != NULL ? chat.connection_error : "turbomost (demo)";
    const int cols = MIN (str_term_width1 (status) + 2, r->cols);

    if (r->lines < 2 || cols < 3 || widget_get_state (WIDGET (chat.menu), WST_FOCUSED))
        return;

    tty_setcolor (STATUSBAR_COLOR);
    tty_fill_region (r->y, r->x + r->cols - cols, 1, cols, ' ');
    tty_gotoyx (r->y, r->x + r->cols - cols + 1);
    tty_print_string (str_fit_to_term (status, cols - 2, J_LEFT_FIT));
}

/* --------------------------------------------------------------------------------------------- */

static int
chat_frame_color (gboolean active)
{
    return active ? EDITOR_FRAME_ACTIVE_COLOR : EDITOR_FRAME_COLOR;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_frame (const Widget *w, const char *title, gboolean active)
{
    const WRect *r = &w->rect;

    tty_setcolor (chat_frame_color (active));
    tty_draw_box (r->y - 1, r->x - 1, r->lines + 2, r->cols + 2, TRUE);
    tty_gotoyx (r->y - 1, r->x);
    tty_setcolor (chat.title_color);
    tty_print_string (str_trunc (title, r->cols));
}

/* --------------------------------------------------------------------------------------------- */

static const char *
chat_composer_title (void)
{
    if (chat.showing_md)
        return " Preview ";
    if (chat.edit_id != NULL)
        return chat_saving_edit () ? " Saving edit " : " Edit message ";
    return chat.thread_active ? " Reply " : " Compose ";
}

/* --------------------------------------------------------------------------------------------- */

/* The names of the files on the bottom of the composer's frame */
static void
chat_draw_attached (const WRect *area)
{
    const GPtrArray *files = chat_attached ();
    g_autoptr (GString) line = g_string_new (" ");
    g_autofree char *remove = keymap_hint (chat_map, CK_Cancel, ": ", _ ("remove"));

    for (guint i = 0; i < files->len; i++)
    {
        g_autofree char *name =
            model_label (((const post_file_t *) g_ptr_array_index ((GPtrArray *) files, i))->name);

        g_string_append_printf (line, "%s%s %s", i != 0 ? ", " : "", chat.glyph_file, name);
    }
    g_string_append_printf (line, "  %s ", remove);
    tty_setcolor (chat.title_color);
    tty_gotoyx (area->y + area->lines, area->x);
    tty_print_string (str_trunc (line->str, area->cols));
}

/* --------------------------------------------------------------------------------------------- */

/* Whether the messages or the files of the channel are on the screen */
static gboolean
chat_main_visible (void)
{
    return widget_get_state (WIDGET (chat.feed), WST_VISIBLE)
        || widget_get_state (WIDGET (chat.files), WST_VISIBLE);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_no_files (void)
{
    const WRect *r = &WIDGET (chat.files)->rect;
    const char *text = _ ("No files in the messages loaded");
    const int width = str_term_width1 (text);

    if (!widget_get_state (WIDGET (chat.files), WST_VISIBLE) || files_table_count () != 0
        || r->lines < 3 || r->cols < width)
        return;
    tty_setcolor (EDITOR_NORMAL_COLOR);
    tty_gotoyx (r->y + r->lines / 2, r->x + (r->cols - width) / 2);
    tty_print_string (text);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_lines (void)
{
    const WRect *r = &WIDGET (chat.dlg)->rect;
    const WRect *area = &WIDGET (chat.area)->rect;
    const gboolean tree_active = widget_get_state (WIDGET (chat.list), WST_FOCUSED);
    const gboolean channel_active = !tree_active && !chat.thread_active;
    const gboolean thread_active = !tree_active && chat.thread_active;
    const gboolean trace = chat_showing_trace ();
    const chat_server_t *server = chat_many_servers ()
        ? chat_server_of_session (trace ? chat_log_session () : chat.session) : NULL;
    const char *name = trace ? "Connection" : chat.channel != NULL ? chat.channel->name : "Messages";
    g_autofree char *title = g_strdup_printf (" %s%s%s ", name, server != NULL ? " | " : "",
                                              server != NULL ? server->name : "");
    g_autofree char *tree_title = g_strdup_printf (" %s ", chat.team != NULL ? chat.team
                                                   : chat_many_servers () ? "Servers"
                                                   : chat.session != NULL ? "Channels" : "Core Team");

    if (chat_has_frames ())
    {
        chat_frame (WIDGET (chat.list), tree_title, tree_active);
        if (chat_main_visible ())
            chat_frame (WIDGET (chat.feed), title, channel_active);
        if (widget_get_state (WIDGET (chat.thread_feed), WST_VISIBLE))
        {
            g_autofree char *back = keymap_hint (chat_map, CK_Cancel, ": ", "Back");
            g_autofree char *thread = g_strconcat (" Thread | ", back, " ", (char *) NULL);

            chat_frame (WIDGET (chat.thread_feed), thread, thread_active);
        }
        chat_frame (WIDGET (chat.area), chat_composer_title (), !tree_active);
        if (chat_attached () != NULL && chat.edit_id == NULL)
            chat_draw_attached (area);
        if (chat.split_thread)
        {
            const WRect *other = &WIDGET (chat.thread_active ? chat.feed : chat.thread_feed)->rect;
            g_autofree char *tab = keymap_hint (chat_map, CK_Tab, ": ", chat.thread_active
                                                ? "Write in channel" : "Reply in thread");
            g_autofree char *hint = g_strconcat (" ", tab, " ", (char *) NULL);

            tty_setcolor (EDITOR_FRAME_COLOR);
            tty_gotoyx (other->y + other->lines, other->x);
            tty_print_string (str_trunc (hint, other->cols));
        }
    }
    else
    {
        tty_setcolor (EDITOR_FRAME_COLOR);
        if (widget_get_state (WIDGET (chat.list), WST_VISIBLE))
            tty_draw_vline (r->y + 1, area->x - 1, mc_tty_frm[MC_TTY_FRM_VERT],
                           r->lines - 1 - chat_has_keybar (r));
        if (r->lines >= 4)
        {
            tty_draw_hline (area->y - 1, area->x, mc_tty_frm[MC_TTY_FRM_HORIZ], area->cols);
            tty_gotoyx (area->y - 1, area->x);
            tty_print_string (str_trunc (chat.thread_active ? " Thread " : title, area->cols));
        }
    }
}

/* --------------------------------------------------------------------------------------------- */

static int
chat_max_composer_lines (const WRect *r, int border, int header, int divider)
{
    return MAX (1, MIN (r->lines / 2 - 2 * border,
                        r->lines - header - divider - 2 * border - 1));
}

/* --------------------------------------------------------------------------------------------- */

static int
chat_clamp_tree_width (const WRect *r, int width)
{
    const int max_width = MAX (5, r->cols - 12);

    return CLAMP (width, MIN (12, max_width), max_width);
}

/* --------------------------------------------------------------------------------------------- */

/* Place a button on the top frame of the composer, its right end at x, if the title leaves room. */
static int
chat_place_button (WButton *button, int x, gboolean framed)
{
    const WRect *area = &WIDGET (chat.area)->rect;
    const int width = button_get_width (button);
    const int left = x - width;
    const gboolean fits = framed && left > area->x + str_term_width1 (chat_composer_title ());

    widget_set_visibility (WIDGET (button), fits);
    if (fits)
        widget_set_size (WIDGET (button), area->y - 1, left, 1, width);
    return left - 1;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_layout (void)
{
    const WRect *r = &WIDGET (chat.dlg)->rect;
    const gboolean keybar_visible = chat_has_keybar (r);
    const int body_lines = r->lines - keybar_visible;
    const int border = chat_has_frames () ? 1 : 0;
    const int header = r->lines >= 2 ? 1 : 0;
    const int divider = border != 0 ? 2 : r->lines >= 4 ? 1 : 0;
    const int list_width = r->cols >= 16 && r->lines >= 2
        ? (chat.tree_width > 0 ? chat_clamp_tree_width (r, chat.tree_width)
                               : MIN (LIST_COLS, r->cols / 3)) : 0;
    const int list_cols = list_width - 2 * border;
    const int left = list_width + (list_width > 0 && border == 0 ? 1 : 0);
    const int cols = r->cols - left - 2 * border;
    const gboolean list_visible = list_cols > 0;
    const gboolean split = chat.thread_id != NULL && border != 0 && cols >= 52;
    const int thread_cols = split ? CLAMP (cols / 3, 24, cols - 26) : cols;
    const int main_cols = split ? cols - thread_cols - 2 : cols;
    const int main_x = r->x + left + border;
    const int thread_x = split ? main_x + main_cols + 2 : main_x;
    const int full_lines = body_lines - header - 2 * border;
    const int composer_cols = chat.thread_active ? thread_cols : main_cols;
    const int composer_x = chat.thread_active ? thread_x : main_x;
    const WRect *area = &WIDGET (chat.area)->rect;

    if (area->cols != composer_cols)
        widget_set_size (WIDGET (chat.area), area->y, composer_x, area->lines, composer_cols);

    const int area_lines = CLAMP (MAX (chat.composer_lines, textarea_visual_lines (chat.area)), 1,
                                  chat_max_composer_lines (r, border, header, divider));
    const int feed_lines = full_lines - divider - area_lines;
    const gboolean main_visible = feed_lines > 0 && (!chat.thread_active || split);
    const gboolean feed_visible = main_visible && !chat.showing_files;
    const gboolean files_visible = main_visible && chat.showing_files;
    const gboolean thread_visible = feed_lines > 0 && chat.thread_id != NULL
        && (chat.thread_active || split);
    const int composer_y = r->y + body_lines - area_lines - border;

    chat.split_thread = split;
    widget_set_visibility (WIDGET (chat.keybar), keybar_visible);
    if (keybar_visible)
        widget_set_size (WIDGET (chat.keybar), r->y + body_lines, r->x, 1, r->cols);

    if ((!list_visible && widget_get_state (WIDGET (chat.list), WST_FOCUSED))
        || (!feed_visible && widget_get_state (WIDGET (chat.feed), WST_FOCUSED))
        || (!files_visible && widget_get_state (WIDGET (chat.files), WST_FOCUSED))
        || (!thread_visible && widget_get_state (WIDGET (chat.thread_feed), WST_FOCUSED)))
        widget_select (chat.showing_md ? WIDGET (chat.preview) : WIDGET (chat.area));

    widget_set_state (WIDGET (chat.list), WST_VISIBLE, list_visible);
    widget_set_visibility (WIDGET (chat.list->bar), list_visible);
    widget_set_state (WIDGET (chat.feed), WST_VISIBLE, feed_visible);
    widget_set_visibility (WIDGET (feed_scrollbar (chat.feed)), feed_visible);
    widget_set_state (WIDGET (chat.thread_feed), WST_VISIBLE, thread_visible);
    widget_set_visibility (WIDGET (feed_scrollbar (chat.thread_feed)), thread_visible);
    widget_set_visibility (WIDGET (feed_scrollbar (chat.preview)), chat.showing_md);
    if (list_visible)
        widget_set_size (WIDGET (chat.list), r->y + header + border, r->x + border,
                         full_lines, list_cols);
    widget_set_visibility (WIDGET (chat.files), files_visible);
    if (files_visible)
        widget_set_size (WIDGET (chat.files), r->y + header + border, main_x,
                         chat.thread_active ? full_lines : feed_lines, main_cols);
    if (main_visible)
        widget_set_size (WIDGET (chat.feed), r->y + header + border, main_x,
                         chat.thread_active ? full_lines : feed_lines, main_cols);
    if (thread_visible)
        widget_set_size (WIDGET (chat.thread_feed), r->y + header + border, thread_x,
                         chat.thread_active ? feed_lines : full_lines, thread_cols);
    widget_set_size (WIDGET (chat.area), composer_y, composer_x, area_lines, composer_cols);
    widget_set_size (WIDGET (chat.preview), composer_y, composer_x, area_lines, composer_cols);
    if (chat.showing_md)
    {
        widget_set_visibility (WIDGET (chat.preview), TRUE);
        widget_set_visibility (WIDGET (chat.area), FALSE);
    }
    else
    {
        widget_set_visibility (WIDGET (chat.area), TRUE);
        widget_set_visibility (WIDGET (chat.preview), FALSE);
    }

    {
        const int width = tabset_get_row_width (chat.tabs);
        const int title = chat.channel != NULL ? str_term_width1 (chat.channel->name) + 3 : 14;
        const gboolean fits = main_visible && border != 0 && title + width + 1 <= main_cols;

        widget_set_visibility (WIDGET (chat.tabs), fits);
        if (fits)
            widget_set_size (WIDGET (chat.tabs), r->y + header, main_x + main_cols - width - 1, 1, width);
    }

    const int button_x =
        chat_place_button (chat.md_button, composer_x + composer_cols - 1, border != 0);

    (void) chat_place_button (chat.emoji_button, button_x, border != 0);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_toggle_md (void)
{
    if (chat_saving_edit ())
        return;

    chat.showing_md = !chat.showing_md;
    if (chat.showing_md)
    {
        g_autofree char *text = textarea_get_text (chat.area);

        feed_set_preview (chat.preview, text);
    }
    else
        feed_set_preview (chat.preview, NULL);
    chat_layout ();
    widget_select (chat.showing_md ? WIDGET (chat.preview) : WIDGET (chat.area));
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_pick_emoji (void)
{
    const char *symbol;

    if (chat_saving_edit ())
        return;
    if (chat.showing_md)
        chat_toggle_md ();
    widget_select (WIDGET (chat.area));
    symbol = emoji_picker_run (&WIDGET (chat.area)->rect);
    if (symbol != NULL)
    {
        g_autoptr (GString) text = g_string_new (symbol);

        send_message (chat.area, NULL, MSG_PASTE, 0, text);
    }
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

static int
chat_button_pressed (WButton *button, int action)
{
    (void) action;
    if (button == chat.emoji_button)
        chat_pick_emoji ();
    else
        chat_toggle_md ();
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

static const int *
chat_button_colors (const Widget *w)
{
    chat.button_colors[DLG_COLOR_NORMAL] = w == CONST_WIDGET (chat.md_button) && chat.showing_md
        ? chat.title_color : EDITOR_FRAME_ACTIVE_COLOR;
    return chat.button_colors;
}

/* --------------------------------------------------------------------------------------------- */

static WButton *
chat_button_new (const char *text)
{
    WButton *button = button_new (0, 0, B_USER, NARROW_BUTTON, text, chat_button_pressed);

    // The composer keeps the focus, and Tab keeps to the panes.
    widget_set_options (WIDGET (button), WOP_SELECTABLE | WOP_WANT_HOTKEY, FALSE);
    WIDGET (button)->get_colors = chat_button_colors;
    return button;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_widget_hit (const Widget *w, int x, int y)
{
    const WRect *r = &w->rect;

    return widget_get_state (w, WST_VISIBLE) && x >= r->x && x < r->x + r->cols && y >= r->y
        && y < r->y + r->lines;
}

/* --------------------------------------------------------------------------------------------- */

/* The frames take the mouse first. Whether they have to leave it to what is drawn on them. */
static gboolean
chat_over_control (int x, int y)
{
    WScrollBar *bars[] = { chat.list->bar, feed_scrollbar (chat.feed),
                           feed_scrollbar (chat.thread_feed), feed_scrollbar (chat.preview) };

    for (guint i = 0; i < G_N_ELEMENTS (bars); i++)
        if (scrollbar_needed (bars[i]) && chat_widget_hit (WIDGET (bars[i]), x, y))
            return TRUE;
    return chat_widget_hit (WIDGET (chat.emoji_button), x, y)
        || chat_widget_hit (WIDGET (chat.md_button), x, y);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_mouse (Widget *w, mouse_msg_t msg, mouse_event_t *event)
{
    const int border = chat_has_frames () ? 1 : 0;
    const WRect *area = &WIDGET (chat.area)->rect;
    const WRect *tree = &WIDGET (chat.list)->rect;
    const int tree_edge = tree->x + tree->cols;
    const int tree_width = tree_edge - w->rect.x + border;
    const int x = w->rect.x + event->x;
    const int y = w->rect.y + event->y;

    if (widget_get_state (WIDGET (chat.menu), WST_FOCUSED)
        || (msg == MSG_MOUSE_DOWN && y == w->rect.y && w->rect.lines >= 2))
    {
        event->result.abort = TRUE;
        return;
    }
    if (msg == MSG_MOUSE_MOVE)
    {
        feed_hover (chat.feed, x, y);
        return;
    }

    if (msg == MSG_MOUSE_DOWN && (event->buttons & GPM_B_LEFT) != 0 && !chat_over_control (x, y))
    {
        if (chat.split_thread)
        {
            WFeed *inactive = chat.thread_active ? chat.feed : chat.thread_feed;
            const WRect *other = &WIDGET (inactive)->rect;

            if (widget_get_state (WIDGET (inactive), WST_VISIBLE)
                && x >= other->x && x < other->x + other->cols
                && y >= other->y && y < other->y + other->lines
                && !(chat.thread_active && feed_reply_hit (chat.feed, x - other->x, y - other->y))
                && feed_link_at (inactive, x - other->x, y - other->y) == NULL)
            {
                feed_select_at (inactive, y - other->y);
                chat_save_draft ();
                chat_focus_composer (!chat.thread_active);
                return;
            }
        }
        if ((chat.thread_active ? widget_get_state (WIDGET (chat.thread_feed), WST_VISIBLE)
                                : chat_main_visible ())
            && x >= area->x - border && x < area->x + area->cols + border
            && y < area->y && y >= area->y - 1 - border)
        {
            chat.resize = CHAT_RESIZE_COMPOSER;
            chat.resize_start = y;
            chat.resize_size = area->lines;
            return;
        }

        if (widget_get_state (WIDGET (chat.list), WST_VISIBLE)
            && x >= tree_edge && x <= tree_edge + border && y > w->rect.y)
        {
            chat.resize = CHAT_RESIZE_TREE;
            chat.resize_start = x;
            chat.resize_size = tree_width;
            return;
        }
    }
    if (chat.resize != CHAT_RESIZE_NONE && msg == MSG_MOUSE_DRAG)
    {
        if (chat.resize == CHAT_RESIZE_COMPOSER)
        {
            const int max_lines = chat_max_composer_lines (&w->rect, border, 1, 1 + border);
            const int lines = CLAMP (chat.resize_size + chat.resize_start - y, 1, max_lines);

            if (lines == area->lines)
                return;
            chat.composer_lines = lines;
        }
        else
        {
            const int width = chat_clamp_tree_width (&w->rect, chat.resize_size + x - chat.resize_start);

            if (width == tree_width)
                return;
            chat.tree_width = width;
        }

        chat_layout ();
        widget_draw (w);
        return;
    }
    if (chat.resize != CHAT_RESIZE_NONE && msg == MSG_MOUSE_UP)
    {
        chat.resize = CHAT_RESIZE_NONE;
        return;
    }

    dlg_default_mouse_callback (w, msg, event);
}

/* --------------------------------------------------------------------------------------------- */

static const int *
chat_tab_colors (const Widget *w)
{
    static dlg_colors_t colors;

    (void) w;
    colors[DLG_COLOR_NORMAL] = chat_frame_color (TRUE);
    colors[DLG_COLOR_HOT_NORMAL] = colors[DLG_COLOR_NORMAL];
    colors[DLG_COLOR_SELECTED_NORMAL] = chat.title_color;
    colors[DLG_COLOR_SELECTED_FOCUS] = chat.title_color;
    return colors;
}

/* --------------------------------------------------------------------------------------------- */

/* A click opens a file, as it does in the feed. */
static void
chat_files_click (Widget *w, mouse_msg_t msg, mouse_event_t *event)
{
    const gboolean on_row = event->x >= 0 && event->x < w->rect.cols - 1 && event->y > 0
        && event->y <= files_table_count () - chat.files->top && event->y < w->rect.lines;

    if (msg != MSG_MOUSE_CLICK)
        chat.files_mouse (w, msg, event);
    else if (on_row && (event->buttons & GPM_B_LEFT) != 0)
        send_message (w->owner, w, MSG_NOTIFY, CK_Enter, NULL);
}

/* --------------------------------------------------------------------------------------------- */

static const int *
chat_tree_colors (const Widget *w)
{
    (void) w;
    return chat.tree_colors;
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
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

static void
chat_free_glyphs (void)
{
    g_free (chat.glyph_closed);
    g_free (chat.glyph_open);
    g_free (chat.glyph_direct);
    g_free (chat.glyph_group);
    g_free (chat.glyph_public);
    g_free (chat.glyph_private);
    g_free (chat.glyph_file);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_load_glyphs (void)
{
    chat_free_glyphs ();
    chat.glyph_closed = mc_skin_get ("widget-editor", "tree-closed-char", ">");
    chat.glyph_open = mc_skin_get ("widget-editor", "tree-open-char", "v");
    chat.glyph_direct = mc_skin_get ("widget-editor", "chat-direct-char", "@");
    chat.glyph_group = mc_skin_get ("widget-editor", "chat-group-char", "&");
    chat.glyph_public = mc_skin_get ("widget-editor", "chat-public-char", "#");
    chat.glyph_private = mc_skin_get ("widget-editor", "chat-private-char", "*");
    chat.glyph_file = mc_skin_get ("widget-editor", "chat-file-char", "+");
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_load_colors (void)
{
    const int current = skin_color ("chatcurrent", -1);

    chat.title_color = skin_color_on_plain ("chattitle", EDITOR_BOLD_COLOR);
    memcpy (chat.tree_colors, dialog_colors, sizeof (chat.tree_colors));
    chat.tree_colors[DLG_COLOR_NORMAL] = EDITOR_NORMAL_COLOR;
    chat.tree_colors[DLG_COLOR_HOT_NORMAL] = CORE_NORMAL_COLOR;
    chat.tree_colors[DLG_COLOR_FRAME] = EDITOR_FRAME_COLOR;
    chat.tree_colors[DLG_COLOR_TITLE] = chat.title_color;
    if (current >= 0)
    {
        chat.tree_colors[DLG_COLOR_SELECTED_FOCUS] = current;
        chat.tree_colors[DLG_COLOR_HOT_FOCUS] = current;
    }
    chat.tree_colors[DLG_COLOR_SELECTED_NORMAL] =
        skin_color ("chatcurrentquiet", chat.tree_colors[DLG_COLOR_SELECTED_NORMAL]);
    textarea_set_colors (chat.area, skin_color ("chatcompose", CORE_INPUT_COLOR),
                         skin_color ("chatcomposequiet", CORE_INPUT_UNCHANGED_COLOR));
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_apply_skin (void)
{
    chat_load_glyphs ();
    chat_load_colors ();
    feed_apply_skin (chat.feed);
    feed_apply_skin (chat.thread_feed);
    feed_apply_skin (chat.preview);
    scrollbar_set_look (chat.list->bar, &mc_skin_scrollbar_vert);
    scrollbar_set_look (chat.area->scrollbar, &mc_skin_scrollbar_vert);
    scrollbar_set_look (chat.files->bar, &mc_skin_scrollbar_vert);
    scrollbar_set_look (chat.menu->bar, &mc_skin_scrollbar_vert);
    chat_tree_refresh (chat_tree_current ());
}

/* --------------------------------------------------------------------------------------------- */

/* Look further back for files, while there is room for them. */
static void
chat_files_older (void)
{
    if (chat.session != NULL && chat.showing_files && chat.files_pages > 0
        && files_table_count () < table_data_lines (chat.files))
    {
        chat.files_pages--;
        mm_session_older (chat.session, chat.channel);
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_files_update (void)
{
    g_autofree char *count = NULL;

    files_table_update (chat.files, chat.channel);
    if (files_table_count () != 0)
        count = g_strdup_printf ("%d", files_table_count ());
    tabset_set_note (chat.tabs, 1, count);
    chat_layout ();
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_show_files (gboolean show)
{
    if (chat.showing_files == show)
        return;
    if (show && chat.showing_log)
        chat_toggle_log ();

    chat.showing_files = show;
    tabset_set_current (chat.tabs, show ? 1 : 0);
    chat_files_update ();
    widget_select (show && widget_get_state (WIDGET (chat.files), WST_VISIBLE)
                   ? WIDGET (chat.files) : WIDGET (chat.area));
    widget_draw (WIDGET (chat.dlg));
    if (show)
    {
        chat.files_pages = FILES_PAGES;
        chat_files_older ();
    }
}

/* --------------------------------------------------------------------------------------------- */

/* The post the user means: that of the file, or the one selected in the feed */
static const post_t *
chat_selected_post (void)
{
    const files_row_t *row = files_table_current (chat.files);

    if (!widget_get_state (WIDGET (chat.files), WST_VISIBLE) || chat.thread_active)
        return feed_selected_post (chat_active_feed ());
    for (guint i = 0; row != NULL && chat.channel != NULL && i < chat.channel->posts->len; i++)
    {
        const post_t *post = g_ptr_array_index (chat.channel->posts, i);

        if (g_strcmp0 (post->id, row->post_id) == 0)
            return post;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* Ask for a server; NULL if cancelled. */
static chat_server_t *
chat_pick_server (const char *title)
{
    Listbox *list = listbox_window_new ((int) chat.servers->len, 50, title, NULL);

    for (guint i = 0; i < chat.servers->len; i++)
    {
        chat_server_t *server = g_ptr_array_index (chat.servers, i);
        g_autofree char *line = g_strdup_printf (
            "%s: %s", server->name, server->session != NULL ? mm_session_status (server->session)
                                                            : _ ("no connection"));

        LISTBOX_APPEND_TEXT (list, 0, line, server, FALSE);
    }
    return listbox_run_with_data (list, chat_server_of_session (chat.session));
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_toggle_log (void)
{
    if (chat.session == NULL)
    {
        message (0, _ ("Connection log"), "%s", _ ("There is no connection in the demo."));
        return;
    }
    if (!chat.showing_log)
    {
        chat.log = NULL;
        if (chat_many_servers ())
        {
            const chat_server_t *server = chat_pick_server (_ ("Connection log"));

            if (server == NULL)
                return;
            chat.log = server->session;
        }
        chat_show_files (FALSE);
        if (chat.thread_id != NULL)
            chat_set_thread (NULL);
    }
    chat.showing_log = !chat.showing_log;
    chat_show_feed ();
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_copy (void)
{
    const post_t *post = chat_selected_post ();

    if (post == NULL)
    {
        message (0, _ ("Copy"), "%s", _ ("Select a message first."));
        return;
    }
    mc_event_raise (MCEVENT_GROUP_CORE, "clipboard_text_to_file", post->text);
    mc_event_raise (MCEVENT_GROUP_CORE, "clipboard_file_to_ext_clip", NULL);
}

/* --------------------------------------------------------------------------------------------- */

static post_t *
chat_find_post (const char *id)
{
    for (guint i = 0; chat.channel != NULL && i < chat.channel->posts->len; i++)
    {
        post_t *post = g_ptr_array_index (chat.channel->posts, i);

        if (g_strcmp0 (post->id, id) == 0)
            return post;
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_has_replies (const post_t *post)
{
    for (guint i = 0; i < chat.channel->posts->len; i++)
    {
        const post_t *other = g_ptr_array_index (chat.channel->posts, i);

        if (!other->deleted && g_strcmp0 (other->root_id, post->id) == 0)
            return TRUE;
    }
    return post->reply_count != 0;
}

/* --------------------------------------------------------------------------------------------- */

/* The first post of the open thread may be deleted here or by someone else. */
static void
chat_leave_deleted_thread (void)
{
    const post_t *root = chat.thread_id != NULL ? chat_find_post (chat.thread_id) : NULL;

    if (root != NULL && root->deleted)
        chat_set_thread (NULL);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_delete (void)
{
    const post_t *post = chat_selected_post ();
    g_autofree char *id = NULL;
    g_autofree char *line = NULL;
    g_autofree char *label = NULL;
    g_autofree char *question = NULL;
    channel_t *channel = chat.channel;

    if (post == NULL)
    {
        message (0, _ ("Delete message"), "%s", _ ("Select a message first."));
        return;
    }
    if (!chat_own_post (post))
    {
        message (0, _ ("Delete message"), "%s", _ ("You can only delete your own messages."));
        return;
    }

    id = g_strdup (post->id);
    line = g_strdelimit (g_strdup (post->text), "\n\t", ' ');
    label = model_label (line);
    question = g_strdup_printf ("%s\n\n%s%s", _ ("Delete this message for everyone?"),
                                str_trunc (label, MAX (10, COLS - 20)),
                                chat_has_replies (post) ? _ ("\n\nIts replies will be deleted too.") : "");
    query_set_sel (1);
    if (query_dialog (_ ("Delete message"), question, D_ERROR, 2, _ ("&Delete"), _ ("&Cancel")) != 0)
        return;

    // The network goes on while the question is asked.
    if (chat.channel != channel)
        return;
    if (chat.edit_id != NULL && strcmp (chat.edit_id, id) == 0 && !chat_saving_edit ())
        chat_finish_edit ();
    g_hash_table_foreach_remove (chat.edits, chat_edit_has_id, id);
    if (chat.session != NULL)
        (void) mm_session_delete (chat.session, channel, id);
    else
    {
        channel_delete_post (channel, chat_find_post (id));
        feed_changed (chat.feed);
        feed_changed (chat.thread_feed);
        chat_leave_deleted_thread ();
    }
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

/* The channels under a node, in the order of the tree */
static void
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

static void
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

static void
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

static void
chat_open_node (mctree_node_t *node)
{
    for (mctree_node_t *parent = node->parent; parent != NULL; parent = parent->parent)
        mctree_node_expand (chat.tree, parent);
    if (node->data != chat.channel)
        chat_select_channel (node->data);
    chat_tree_refresh (node);
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_demo_search (const char *terms)
{
    g_autoptr (fuzzy_t) fuzzy = fuzzy_new (terms);

    g_ptr_array_set_size (chat.found, 0);
    for (guint i = 0; i < chat.channels->len; i++)
    {
        channel_t *channel = g_ptr_array_index (chat.channels, i);

        for (guint j = 0; j < channel->posts->len; j++)
        {
            post_t *post = g_ptr_array_index (channel->posts, j);

            if (fuzzy_match (fuzzy, post->text) != FUZZY_NONE)
            {
                mm_found_t *found = g_new (mm_found_t, 1);

                found->channel = channel;
                found->post = post;
                g_ptr_array_insert (chat.found, 0, found);
            }
        }
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_search_start (const char *terms)
{
    // The session is about to free what it found before.
    g_ptr_array_set_size (chat.merged, 0);
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (server->session != NULL)
            mm_session_search (server->session, terms);
    }
    if (chat.session == NULL)
        chat_demo_search (terms);
}

/* --------------------------------------------------------------------------------------------- */

static gint
chat_found_newer (gconstpointer a, gconstpointer b)
{
    const gint64 first = (*(const mm_found_t *const *) a)->post->time_ms;
    const gint64 second = (*(const mm_found_t *const *) b)->post->time_ms;

    return first < second ? 1 : first > second ? -1 : 0;
}

/* --------------------------------------------------------------------------------------------- */

static const GPtrArray *
chat_search_found (gboolean *busy)
{
    *busy = FALSE;
    if (chat.session == NULL)
        return chat.found;

    g_ptr_array_set_size (chat.merged, 0);
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);
        const GPtrArray *found;
        gboolean searching = FALSE;

        if (server->session == NULL)
            continue;
        found = mm_session_found (server->session, &searching);
        *busy |= searching;
        for (guint j = 0; j < found->len; j++)
            g_ptr_array_add (chat.merged, g_ptr_array_index ((GPtrArray *) found, j));
    }
    g_ptr_array_sort (chat.merged, chat_found_newer);
    return chat.merged;
}

/* --------------------------------------------------------------------------------------------- */

/* Show a post of this channel among the messages. */
static void
chat_go_to_post (const char *id, const char *root_id)
{
    chat_show_files (FALSE);
    if (chat.showing_log)
        chat_toggle_log ();
    if (chat.thread_id != NULL)
        chat_set_thread (NULL);
    if (root_id == NULL && !chat_showing_trace () && feed_show_post (chat.feed, id))
        widget_select (WIDGET (chat.feed));
    else
    {
        // An old post or a reply is not in the feed: its thread can be loaded alone.
        chat_set_thread (root_id != NULL ? root_id : id);
        if (!feed_show_post (chat.thread_feed, id))
        {
            g_free (chat.goto_id);
            chat.goto_id = g_strdup (id);
        }
    }
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_search_all (const char *text)
{
    static const search_source_t source = { chat_search_start, chat_search_found };
    const mm_found_t *found = search_window_run (text, &source);
    g_autoptr (GPtrArray) nodes = g_ptr_array_new ();
    g_autofree char *id = NULL;
    g_autofree char *root = NULL;

    if (found == NULL)
        return;

    id = g_strdup (found->post->id);
    root = g_strdup (found->post->root_id);
    chat_tree_collect (chat.tree->root, FALSE, nodes);
    for (guint i = 0; i < nodes->len; i++)
    {
        mctree_node_t *node = g_ptr_array_index (nodes, i);

        if (node->data == found->channel)
            chat_open_node (node);
    }
    if (chat.channel != found->channel)
        return;

    chat_go_to_post (id, root);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_search (void)
{
    WFeed *feed = chat_active_feed ();

    if (!chat.thread_active)
        chat_show_files (FALSE);

    if (feed_search_text (feed) != NULL)
        feed_search_step (feed, -1);
    else if (widget_get_state (WIDGET (feed), WST_VISIBLE)
             && (feed == chat.thread_feed || !chat_showing_trace ()))
    {
        widget_select (WIDGET (feed));
        feed_search_start (feed);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* A key while the feed is searched. FALSE for a key that ends the search and has its usual use. */
static gboolean
chat_search_key (int key)
{
    WFeed *feed = chat_active_feed ();

    switch (key)
    {
    case ESC_CHAR:
        feed_search_stop (feed, TRUE);
        widget_select (WIDGET (chat.area));
        return TRUE;
    case '\n':
    {
        g_autofree char *text = g_strdup (feed_search_text (feed));
        const gboolean found = feed_search_found (feed);

        feed_search_stop (feed, FALSE);
        if (!found && *text != '\0')
            chat_search_all (text);
        return TRUE;
    }
    case KEY_UP:
        feed_search_step (feed, -1);
        return TRUE;
    case KEY_DOWN:
        feed_search_step (feed, 1);
        return TRUE;
    default:
        if (key == KEY_BACKSPACE || (key >= ' ' && key < 256))
        {
            feed_search_key (feed, key);
            return TRUE;
        }
        if (keybind_lookup_keymap_command (chat_map, key) != CK_Search)
            feed_search_stop (feed, FALSE);
        return FALSE;
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_next_unread (void)
{
    g_autoptr (GPtrArray) nodes = g_ptr_array_new ();
    guint current = 0;

    chat_tree_collect (chat.tree->root, FALSE, nodes);
    for (guint i = 0; i < nodes->len; i++)
        if (((mctree_node_t *) g_ptr_array_index (nodes, i))->data == chat.channel)
            current = i;

    for (guint i = 1; i < nodes->len; i++)
    {
        mctree_node_t *node = g_ptr_array_index (nodes, (current + i) % nodes->len);
        channel_t *channel = node->data;

        if (channel->unread > 0 || channel->mentions > 0)
        {
            chat_open_node (node);
            return;
        }
    }
    message (0, _ ("Next unread"), "%s", _ ("There are no unread messages."));
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
chat_enter (void)
{
    if (chat.showing_md)
        chat_toggle_md ();
    else if (widget_get_state (WIDGET (chat.area), WST_FOCUSED))
        chat_send ();
    else if (widget_get_state (WIDGET (chat.list), WST_FOCUSED)
             || (widget_get_state (WIDGET (chat.files), WST_FOCUSED) && files_table_count () != 0))
        return MSG_NOT_HANDLED;
    else
        widget_select (WIDGET (chat.area));
    return MSG_HANDLED;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_cancel (void)
{
    if (chat.showing_md)
        chat_toggle_md ();
    else if (chat.edit_id != NULL)
    {
        if (!chat_saving_edit ())
            chat_finish_edit ();
    }
    else if (chat.showing_log)
        chat_toggle_log ();
    else if (chat.showing_files && !chat.thread_active)
        chat_show_files (FALSE);
    else if (chat_attached () != NULL)
    {
        g_hash_table_remove (chat.attached, chat_composer_key ());
        widget_draw (WIDGET (chat.dlg));
    }
    else if (chat.thread_id != NULL)
        chat_set_thread (NULL);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_reply (WFeed *feed)
{
    const post_t *post = feed_selected_post (feed);

    if (post == NULL)
    {
        widget_select (WIDGET (feed));
        feed_select_last_visible (feed);
    }
    else if (chat.thread_active)
        widget_select (WIDGET (chat.area));
    else
        chat_open_thread (post);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_help (void)
{
    static const keymap_help_t items[] = {
        { CK_Enter, N_ ("Send the message") },
        { CK_ChatNewLine, N_ ("Add a line") },
        { CK_Edit, N_ ("Edit the selected or the last message") },
        { CK_Up, N_ ("Edit the last message if the input is empty") },
        { CK_ChatThread, N_ ("Open the thread of the message") },
        { CK_ChatReply, N_ ("Reply to the selected message") },
        { CK_ChatPaste, N_ ("Paste a picture, files or text") },
        { CK_ChatAttach, N_ ("Attach a file") },
        { CK_ChatFiles, N_ ("Show the files of the channel") },
        { CK_ChatPin, N_ ("Pin the channel to the top, or unpin it") },
        { CK_ChatEmoji, N_ ("Insert an emoji") },
        { CK_ChatPreview, N_ ("Preview Markdown") },
        { CK_Search, N_ ("Search this channel") },
        { CK_ChatSearchAll, N_ ("Search all channels") },
        { CK_Menu, N_ ("Open the menu with all commands") },
        { CK_Tab, N_ ("Switch panes") },
        { CK_Cancel, N_ ("Close the current view") },
        { CK_Quit, N_ ("Quit") },
        { 0, NULL },
    };
    g_autofree char *text = keymap_help (chat_map, items);

    message (0, _("Help"), "%s", text);
}

/* --------------------------------------------------------------------------------------------- */

/* Takes the files. */
static void
chat_attach (GPtrArray *files)
{
    const char *key = chat_composer_key ();
    GPtrArray *attached = chat_attached ();

    if (key == NULL || files->len == 0)
        return;
    if (attached == NULL)
    {
        attached = g_ptr_array_new_with_free_func (post_file_free);
        g_hash_table_insert (chat.attached, g_strdup (key), attached);
    }
    while (files->len != 0)
        g_ptr_array_add (attached, g_ptr_array_steal_index (files, 0));
    if (chat.showing_md)
        chat_toggle_md ();
    widget_select (WIDGET (chat.area));
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_can_attach (void)
{
    if (chat.edit_id != NULL)
        message (0, _ ("Attach file"), "%s", _ ("Files cannot be added to a message sent already."));
    return chat.channel != NULL && chat.edit_id == NULL;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_attach_file (void)
{
    g_autoptr (GPtrArray) files = g_ptr_array_new_with_free_func (post_file_free);
    g_autoptr (GError) error = NULL;
    g_autofree char *path = NULL;
    post_file_t *file;

    if (!chat_can_attach ())
        return;
    path = file_chooser_dialog (_ ("Attach file"), g_get_home_dir (), "turbomost-attach",
                                FILE_CHOOSER_OPEN, 0);
    if (path == NULL)
        return;
    file = attachment_read (path, &error);
    if (file == NULL)
        message (D_ERROR, _ ("Attach file"), "%s", error->message);
    else
    {
        g_ptr_array_add (files, file);
        chat_attach (files);
    }
}

/* --------------------------------------------------------------------------------------------- */

/* Paste whatever the clipboard of the desktop holds. */
static void
chat_paste (void)
{
    g_autoptr (GPtrArray) files = g_ptr_array_new_with_free_func (post_file_free);
    g_autoptr (GError) error = NULL;
    g_autofree char *text = NULL;

    switch (attachment_paste (&text, files, &error))
    {
    case CLIPBOARD_FILES:
        if (!chat_can_attach ())
            break;
        if (error != NULL)
            message (D_ERROR, _ ("Attach file"), "%s", error->message);
        chat_attach (files);
        break;
    case CLIPBOARD_TEXT:
    {
        g_autoptr (GString) paste = g_string_new (text);

        widget_select (WIDGET (chat.area));
        send_message (chat.area, NULL, MSG_PASTE, 0, paste);
        break;
    }
    default:
    {
        g_autofree char *before = textarea_get_text (chat.area);
        g_autofree char *after = NULL;

        // The clipboard of the program
        send_message (chat.area, NULL, MSG_KEY, KEY_M_SHIFT | KEY_IC, NULL);
        after = textarea_get_text (chat.area);
        if (strcmp (before, after) == 0)
            message (0, _ ("Paste"), "%s", _ ("There is no picture, file or text in the clipboard."));
        break;
    }
    }
}

/* --------------------------------------------------------------------------------------------- */

static const post_file_t *
chat_find_file (const char *id)
{
    for (guint i = 0; chat.channel != NULL && i < chat.channel->posts->len; i++)
    {
        const post_t *post = g_ptr_array_index (chat.channel->posts, i);

        for (guint j = 0; post->files != NULL && j < post->files->len; j++)
        {
            const post_file_t *file = g_ptr_array_index (post->files, j);

            if (g_strcmp0 (file->id, id) == 0)
                return file;
        }
    }
    return NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* Where a file to be looked at is or will be. NULL if it has no place. */
static char *
chat_cache_file (const post_file_t *file, gboolean *here)
{
    char *path = attachment_cache_path (file);

    if (path != NULL && file->data != NULL)
    {
        // The demo has the file itself.
        gsize len;
        const char *bytes = g_bytes_get_data (file->data, &len);

        (void) g_file_set_contents (path, bytes, (gssize) len, NULL);
    }
    *here = path != NULL && g_file_test (path, G_FILE_TEST_EXISTS);
    return path;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_takes_picture (const char *name)
{
    return attachment_viewable_name (name) && attachment_is_picture (name);
}

/* --------------------------------------------------------------------------------------------- */

/* From the picture shown to another one in the list of files */
static char *
chat_step_picture (int direction, gboolean *here)
{
    const files_row_t *row = files_table_step (chat.files, direction, chat_takes_picture);
    const post_file_t *file = row != NULL ? chat_find_file (row->file_id) : NULL;
    char *path;

    // The list goes on with older posts.
    if (direction > 0 && chat.session != NULL
        && (row == NULL || table_get_current (chat.files) + 3 >= files_table_count ()))
        mm_session_older (chat.session, chat.channel);
    if (file == NULL)
        return NULL;

    path = chat_cache_file (file, here);
    if (path != NULL && !*here && chat.session != NULL)
        (void) mm_session_download (chat.session, file->id, path);
    return path;
}

/* --------------------------------------------------------------------------------------------- */

/* Show a file that is here. */
static void
chat_view_file (const char *path)
{
    const gboolean from_list = widget_get_state (WIDGET (chat.files), WST_VISIBLE);
    g_autofree char *external = NULL;

    if (!attachment_viewable_file (path))
    {
        message (D_ERROR, _ ("Open file"), "%s", _ ("The file is not what its name says."));
        return;
    }
    external = attachment_is_picture (path)
        ? picture_window_run (path, from_list ? chat_step_picture : NULL) : g_strdup (path);
    if (external != NULL)
        browser_open (external);
}

/* --------------------------------------------------------------------------------------------- */

/* Show a file that nothing can run. Offer to save any other. */
static void
chat_open_file (const char *file_id)
{
    const post_file_t *file = chat_find_file (file_id);
    g_autofree char *id = g_strdup (file_id);
    g_autofree char *path = NULL;

    if (file == NULL)
        return;
    if (attachment_viewable_name (file->name))
    {
        gboolean here;

        path = chat_cache_file (file, &here);
        if (here)
        {
            chat_view_file (path);
            return;
        }
    }
    else
    {
        g_autofree char *question = NULL;

        path = attachment_download_path (file);
        question = g_strdup_printf (_ ("Save the file?\n\n%s"), str_trunc (path, MAX (10, COLS - 10)));
        if (query_dialog (_ ("Save file"), question, 0, 2, _ ("&Save"), _ ("&Cancel")) != 0)
            return;
    }
    if (path != NULL && chat.session != NULL && mm_session_download (chat.session, id, path))
    {
        g_free (chat.open_path);
        chat.open_path = g_steal_pointer (&path);
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_open_selected_file (void)
{
    const files_row_t *row = files_table_current (chat.files);
    const post_t *post = chat_selected_post ();
    const guint count = post != NULL && post->files != NULL ? post->files->len : 0;
    g_autoptr (GPtrArray) ids = g_ptr_array_new_with_free_func (g_free);
    Listbox *list;
    int index = 0;

    if (widget_get_state (WIDGET (chat.files), WST_FOCUSED) && row != NULL)
    {
        chat_open_file (row->file_id);
        return;
    }
    if (count == 0)
    {
        message (0, _ ("Open attachment"), "%s", _ ("Select a message with a file first."));
        return;
    }
    list = count > 1 ? listbox_window_new ((int) count, 40, _ ("Open attachment"), NULL) : NULL;
    for (guint i = 0; i < count; i++)
    {
        const post_file_t *file = g_ptr_array_index (post->files, i);
        g_autofree char *name = model_label (file->name);

        g_ptr_array_add (ids, g_strdup (file->id));
        if (list != NULL)
            LISTBOX_APPEND_TEXT (list, 0, name, NULL, FALSE);
    }
    if (list != NULL)
        index = listbox_run (list);
    if (index >= 0)
        chat_open_file (g_ptr_array_index (ids, index));
}

/* --------------------------------------------------------------------------------------------- */

/* From a file to the message it came with */
static void
chat_go_to_file_post (void)
{
    const files_row_t *row = files_table_current (chat.files);

    if (row != NULL)
    {
        g_autofree char *id = g_strdup (row->post_id);
        g_autofree char *root = g_strdup (row->root_id);

        chat_go_to_post (id, root);
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_resume (void)
{
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (server->session != NULL)
            mm_session_resume (server->session);
    }
}

/* --------------------------------------------------------------------------------------------- */

static char *
chat_get_sound (void)
{
    return mc_config_has_param (mc_global.main_config, CONFIG_APP_SECTION, "sound")
        ? mc_config_get_string (mc_global.main_config, CONFIG_APP_SECTION, "sound", "")
        : g_strdup ("");
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_server_connect (chat_server_t *server)
{
    g_autofree char *token_file = servers_token_file (server->host);
    g_autofree char *cache = g_build_filename (mc_config_get_cache_path (), "http", (char *) NULL);

    server->session =
        mm_session_new (server->host, token_file, cache, chat_session_event, server, NULL);
    if (server->session == NULL)
        chat.connection_error = "Unable to start Mattermost HTTP transport.";
    else
    {
        mm_session_set_notify_rule (server->session,
                                    chat_common_rule ());
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_server_disconnect (chat_server_t *server)
{
    mm_session_t *session = g_steal_pointer (&server->session);

    server->listed = server->online = FALSE;
    server->version = 0;
    if (session == NULL)
        return;

    g_ptr_array_set_size (chat.merged, 0);
    if (chat.log == session)
    {
        chat.log = NULL;
        chat.showing_log = FALSE;
    }
    if (chat.session == session)
    {
        chat_select_channel (NULL);
        chat.session = NULL;
        // No answer about a change of a message will come.
        g_clear_pointer (&chat.saving_id, g_free);
        textarea_set_read_only (chat.area, FALSE);
    }
    // The feed may show the log that goes.
    feed_set_posts (chat.feed, NULL);
    mm_session_free (session);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_server_free (gpointer data)
{
    chat_server_t *server = data;

    mm_session_free (server->session);
    g_free (server->host);
    g_free (server->name);
    g_free (server);
}

/* --------------------------------------------------------------------------------------------- */

static chat_server_t *
chat_server_add (const char *host)
{
    chat_server_t *server = g_new0 (chat_server_t, 1);

    server->host = g_strdup (host);
    server->name = g_strdup (g_str_has_prefix (host, "https://") ? host + strlen ("https://") : host);
    if (g_str_has_suffix (server->name, "/"))
        server->name[strlen (server->name) - 1] = '\0';
    g_ptr_array_add (chat.servers, server);
    return server;
}

/* --------------------------------------------------------------------------------------------- */

/* The servers changed: show one that is there. */
static void
chat_servers_changed (void)
{
    for (guint i = 0; chat.channel == NULL && i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (chat.session == NULL)
            chat.session = server->session;
        if (server->listed)
            chat_select_channel (g_ptr_array_index (
                (GPtrArray *) mm_session_channels (server->session), 0));
    }
    chat_tree_build ();
    chat_show_feed ();
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_sign_in (void)
{
    const int way = query_dialog (_ ("Sign in"), _ ("How do you sign in to the server?"), 0, 3,
                                  _ ("&Token of the browser"), _ ("&Password"), _ ("&Cancel"));
    g_autofree char *host = way == 0 ? login_run ("") : way == 1 ? login_password ("") : NULL;
    chat_server_t *server = NULL;

    if (host == NULL)
        return;
    if (chat.servers->len == 0)
    {
        message (0, _ ("Sign in"), "%s", _ ("Start turbomost again to leave the demo."));
        return;
    }

    for (guint i = 0; i < chat.servers->len; i++)
        if (servers_same (((chat_server_t *) g_ptr_array_index (chat.servers, i))->host, host))
            server = g_ptr_array_index (chat.servers, i);
    if (server != NULL)
        chat_server_disconnect (server);
    else
        server = chat_server_add (host);
    chat_server_connect (server);
    chat_servers_changed ();
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_remove_server (void)
{
    g_autoptr (GError) error = NULL;
    g_autofree char *question = NULL;
    chat_server_t *server;

    if (!chat_many_servers ())
    {
        message (0, _ ("Remove server"), "%s", _ ("There is no other server."));
        return;
    }
    server = chat_pick_server (_ ("Remove server"));
    if (server == NULL)
        return;
    question = g_strdup_printf (_ ("Remove the server and its token from this computer?\n\n%s"),
                                server->name);
    query_set_sel (1);
    if (query_dialog (_ ("Remove server"), question, D_ERROR, 2, _ ("&Remove"), _ ("&Cancel")) != 0)
        return;
    if (!servers_remove (server->host, &error))
    {
        message (D_ERROR, MSG_ERROR, "%s", _ ("Could not save the settings."));
        return;
    }

    // The main token may be now that of another server, which looks for it at its place.
    const gboolean was_main = g_ptr_array_index (chat.servers, 0) == server;

    chat_server_disconnect (server);
    g_ptr_array_remove (chat.servers, server);
    if (was_main)
    {
        chat_server_t *next = g_ptr_array_index (chat.servers, 0);

        chat_server_disconnect (next);
        chat_server_connect (next);
    }
    chat_servers_changed ();
}

/* --------------------------------------------------------------------------------------------- */

/* The session to ask for a channel; NULL if there is none. */
static mm_session_t *
chat_channel_session (const char *title)
{
    chat_server_t *server;

    if (chat.servers->len == 0)
    {
        message (0, title, "%s", _ ("There is no connection in the demo."));
        return NULL;
    }
    server = chat_many_servers () ? chat_pick_server (title) : g_ptr_array_index (chat.servers, 0);
    if (server == NULL)
        return NULL;
    if (server->session == NULL || !mm_session_ready (server->session))
    {
        message (D_ERROR, title, "%s", _ ("The server is not connected."));
        return NULL;
    }
    return server->session;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_pick_start (const char *term)
{
    mm_session_find (chat.pick, chat.pick_people, term);
}

/* --------------------------------------------------------------------------------------------- */

static const GPtrArray *
chat_pick_found (gboolean *busy)
{
    return mm_session_choices (chat.pick, busy);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_join (gboolean people)
{
    static const pick_source_t source = { chat_pick_start, chat_pick_found };
    const char *title = people ? _ ("Direct message") : _ ("Join channel");
    g_autofree char *id = NULL;

    chat.pick = chat_channel_session (title);
    if (chat.pick == NULL)
        return;
    chat.pick_people = people;
    id = pick_window_run (title, people ? _ ("Enter opens the messages") : _ ("Enter joins the channel"),
                          &source);
    if (id == NULL)
        return;
    if (people)
        mm_session_direct (chat.pick, id);
    else
        mm_session_join (chat.pick, id);
}

/* --------------------------------------------------------------------------------------------- */

/* The team of a new channel; NULL if cancelled */
static char *
chat_pick_team (const mm_session_t *session)
{
    g_autoptr (GPtrArray) ids = g_ptr_array_new ();
    GHashTable *teams = mm_session_teams (session);
    GHashTableIter iter;
    gpointer id, name;
    Listbox *list;
    int index;

    g_hash_table_iter_init (&iter, teams);
    if (g_hash_table_size (teams) == 1 && g_hash_table_iter_next (&iter, &id, &name))
        return g_strdup (id);
    if (g_hash_table_size (teams) == 0)
        return NULL;

    list = listbox_window_new ((int) g_hash_table_size (teams), 40, _ ("Team"), NULL);
    while (g_hash_table_iter_next (&iter, &id, &name))
    {
        g_ptr_array_add (ids, id);
        LISTBOX_APPEND_TEXT (list, 0, name, NULL, FALSE);
    }
    index = listbox_run (list);
    return index >= 0 ? g_strdup (g_ptr_array_index (ids, index)) : NULL;
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_new_channel (void)
{
    mm_session_t *session = chat_channel_session (_ ("New channel"));
    g_autofree char *team = session != NULL ? chat_pick_team (session) : NULL;
    g_autofree char *name = NULL;
    gboolean private_channel = FALSE;
    quick_widget_t widgets[] = {
        QUICK_LABELED_INPUT (_ ("Name"), input_label_above, "", NULL, &name, NULL, FALSE, FALSE,
                             INPUT_COMPLETE_NONE),
        QUICK_CHECKBOX (_ ("&Private: only those invited"), &private_channel, NULL),
        QUICK_START_BUTTONS (TRUE, TRUE),
        QUICK_BUTTON (_ ("C&reate"), B_ENTER, NULL, NULL),
        QUICK_BUTTON (_ ("&Cancel"), B_CANCEL, NULL, NULL),
        QUICK_END,
    };
    quick_dialog_t dialog = {
        .rect = { -1, -1, 0, MIN (COLS, 50) },
        .title = _ ("New channel"),
        .widgets = widgets,
    };

    if (team == NULL || quick_dialog (&dialog) != B_ENTER)
        return;
    g_strstrip (name);
    if (*name == '\0' || g_utf8_strlen (name, -1) > 64)
        message (D_ERROR, _ ("New channel"), "%s", _ ("The name must have 1 to 64 letters."));
    else
        mm_session_create (session, team, name, private_channel);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_leave (void)
{
    channel_t *channel = chat.channel;
    g_autofree char *question = NULL;

    if (chat.session == NULL || channel == NULL)
    {
        message (0, _ ("Leave channel"), "%s", _ ("There is no channel to leave."));
        return;
    }
    if (channel->type == 'D' || channel->type == 'G')
    {
        message (0, _ ("Leave channel"), "%s", _ ("Direct messages cannot be left."));
        return;
    }
    question = g_strdup_printf ("%s\n\n%s%s", _ ("Leave this channel?"), channel->name,
                                channel->type == 'P'
                                ? _ ("\n\nIt is private: to come back you must be invited.") : "");
    query_set_sel (1);
    if (query_dialog (_ ("Leave channel"), question, D_ERROR, 2, _ ("&Leave"), _ ("&Cancel")) != 0)
        return;
    // The network goes on while the question is asked.
    if (chat.channel == channel && chat.session != NULL)
        mm_session_leave (chat.session, channel);
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_save_config (void)
{
    if (!mc_config_save_file (mc_global.main_config, NULL))
        message (D_ERROR, MSG_ERROR, "%s", _ ("Could not save the settings."));
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_set_common_rule (notify_t rule)
{
    (void) mc_config_del_key (mc_global.main_config, CONFIG_APP_SECTION, "notifications");
    mc_config_set_string (mc_global.main_config, CONFIG_APP_SECTION, "notify", notify_names[rule]);
    for (guint i = 0; i < chat.servers->len; i++)
    {
        const chat_server_t *server = g_ptr_array_index (chat.servers, i);

        if (server->session != NULL)
            mm_session_set_notify_rule (server->session, rule);
    }
    chat_save_config ();
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_set_sound (const char *sound)
{
    if (*sound != '\0')
        mc_config_set_string (mc_global.main_config, CONFIG_APP_SECTION, "sound", sound);
    else
        (void) mc_config_del_key (mc_global.main_config, CONFIG_APP_SECTION, "sound");
    chat_save_config ();
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_set_channel_rule (const notify_entry_t *entry)
{
    if (entry->channel != NULL)
        entry->channel->notify = entry->rule;
    // The channels of the demo have no IDs.
    if (entry->id != NULL)
    {
        chat_set_notify_rule (NOTIFY_SECTION, entry->id, entry->rule);
        chat_save_config ();
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_set_own_sound (const notify_entry_t *entry)
{
    if (entry->channel != NULL)
    {
        g_free (entry->channel->sound);
        entry->channel->sound = g_strdup (entry->sound);
    }
    if (entry->id == NULL)
        return;
    if (entry->sound != NULL)
        mc_config_set_string (mc_global.main_config, SOUND_SECTION, entry->id, entry->sound);
    else
        (void) mc_config_del_key (mc_global.main_config, SOUND_SECTION, entry->id);
    chat_save_config ();
}

/* --------------------------------------------------------------------------------------------- */

static void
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

static void
chat_notify_rules (void)
{
    static const notify_actions_t actions = {
        chat_set_common_rule, chat_set_channel_rule, chat_set_own_sound,
        chat_get_sound, chat_set_sound
    };
    g_autoptr (GPtrArray) entries = g_ptr_array_new_with_free_func (notify_entry_free);
    g_autoptr (GHashTable) ids = g_hash_table_new (g_str_hash, g_str_equal);
    g_auto (GStrv) keys = mc_config_get_keys (mc_global.main_config, NOTIFY_SECTION, NULL);
    const channel_t *channel;

    for (guint i = 0; i < MAX (1, chat.servers->len); i++)
    {
        const chat_server_t *server =
            chat.servers->len != 0 ? g_ptr_array_index (chat.servers, i) : NULL;
        const GPtrArray *channels = server == NULL ? chat.channels
            : server->listed ? mm_session_channels (server->session) : NULL;

        for (guint j = 0; channels != NULL && j < channels->len; j++)
        {
            channel_t *each = g_ptr_array_index ((GPtrArray *) channels, j);

            g_ptr_array_add (entries, notify_entry_new (each, each->id,
                                                        chat_many_servers () ? server->name : NULL,
                                                        each->notify, each->sound));
            if (each->id != NULL)
                g_hash_table_add (ids, each->id);
        }
    }
    // Rules of channels left and of servers with no connection
    for (char **key = keys; key != NULL && *key != NULL; key++)
    {
        const notify_t rule = chat_notify_rule (NOTIFY_SECTION, *key);

        if (rule != NOTIFY_DEFAULT && !g_hash_table_contains (ids, *key))
        {
            g_autofree char *sound = chat_own_sound (*key);

            g_ptr_array_add (entries, notify_entry_new (NULL, *key, NULL, rule, sound));
        }
    }

    channel = notify_window_run (entries, chat_many_servers (),
                                 chat_common_rule (), chat.channel,
                                 &actions);
    if (channel != NULL)
    {
        mctree_node_t *node = chat_tree_find (chat.tree->root, channel);

        if (node != NULL)
            chat_open_node (node);
        widget_select (WIDGET (chat.area));
    }
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
chat_execute (long command)
{
    WFeed *feed = chat_active_feed ();
    const gboolean composing = widget_get_state (WIDGET (chat.area), WST_FOCUSED);

    switch (command)
    {
    case CK_Help:
        chat_help ();
        return MSG_HANDLED;

    case CK_Edit:
        if (!chat.showing_md && chat_begin_edit (chat_selected_post (), FALSE))
            widget_select (WIDGET (chat.area));
        return MSG_HANDLED;

    case CK_Quit:
        chat.dlg->ret_value = B_CANCEL;
        dlg_close (chat.dlg);
        return MSG_HANDLED;

    case CK_Menu:
        if (WIDGET (chat.dlg)->rect.lines >= 2)
            menubar_activate (chat.menu, TRUE, -1);
        return MSG_HANDLED;

    case CK_About:
        message (0, _ ("About"), "turbomost %s\n%s\n%s", PACKAGE_VERSION,
                 _ ("A Mattermost client on the widgets of bluerig."), "GPL-3.0-or-later");
        return MSG_HANDLED;

    case CK_Copy:
        chat_copy ();
        return MSG_HANDLED;

    case CK_ChatAttach:
        chat_attach_file ();
        return MSG_HANDLED;

    case CK_ChatPaste:
        chat_paste ();
        return MSG_HANDLED;

    case CK_ChatOpenFile:
        chat_open_selected_file ();
        return MSG_HANDLED;

    case CK_Delete:
        chat_delete ();
        return MSG_HANDLED;

    case CK_Search:
        chat_search ();
        return MSG_HANDLED;

    case CK_ChatSearchAll:
        chat_search_all (NULL);
        return MSG_HANDLED;

    case CK_Find:
        chat_find_channel ();
        return MSG_HANDLED;

    case CK_ChatNextUnread:
        chat_next_unread ();
        return MSG_HANDLED;

    case CK_ChatSkin:
        skin_picker_run (chat_apply_skin);
        return MSG_HANDLED;

    case CK_ChatJoin:
        chat_join (FALSE);
        return MSG_HANDLED;

    case CK_ChatDirect:
        chat_join (TRUE);
        return MSG_HANDLED;

    case CK_ChatNewChannel:
        chat_new_channel ();
        return MSG_HANDLED;

    case CK_ChatLeave:
        chat_leave ();
        return MSG_HANDLED;

    case CK_ChatPin:
        chat_pin ();
        return MSG_HANDLED;

    case CK_ChatNotifications:
    case CK_ChatNotifyRules:
        chat_notify_rules ();
        return MSG_HANDLED;

    case CK_ChatSignIn:
        chat_sign_in ();
        return MSG_HANDLED;

    case CK_ChatRemoveServer:
        chat_remove_server ();
        return MSG_HANDLED;

    case CK_ChatLog:
        chat_toggle_log ();
        return MSG_HANDLED;

    case CK_ChatEmoji:
        chat_pick_emoji ();
        return MSG_HANDLED;

    case CK_ChatPreview:
        chat_toggle_md ();
        return MSG_HANDLED;

    case CK_Enter:
        return chat_enter ();

    case CK_Cancel:
        chat_cancel ();
        return MSG_HANDLED;

    case CK_Tab:
        if (chat.thread_id == NULL)
            return MSG_NOT_HANDLED;
        chat_save_draft ();
        chat_focus_composer (!chat.thread_active);
        return MSG_HANDLED;

    case CK_ChatFiles:
        chat_show_files (!chat.showing_files);
        return MSG_HANDLED;

    case CK_ChatReply:
        if (widget_get_state (WIDGET (chat.files), WST_VISIBLE) && !chat.thread_active)
        {
            chat_go_to_file_post ();
            return MSG_HANDLED;
        }
        if (!widget_get_state (WIDGET (feed), WST_VISIBLE))
            return MSG_NOT_HANDLED;
        chat_reply (feed);
        return MSG_HANDLED;

    case CK_ChatThread:
        if (widget_get_state (WIDGET (chat.files), WST_VISIBLE) && !chat.thread_active)
        {
            chat_go_to_file_post ();
            return MSG_HANDLED;
        }
        if (!widget_get_state (WIDGET (chat.feed), WST_VISIBLE))
            return MSG_NOT_HANDLED;
        if (feed_selected_post (chat.feed) == NULL)
            feed_select_last_visible (chat.feed);
        chat_open_thread (feed_selected_post (chat.feed));
        return MSG_HANDLED;

    case CK_ChatNewLine:
        return composing ? send_message (chat.area, NULL, MSG_KEY, '\n', NULL) : MSG_NOT_HANDLED;

    case CK_Up:
        return composing && chat_begin_edit (NULL, TRUE) ? MSG_HANDLED : MSG_NOT_HANDLED;

    case CK_PageUp:
    case CK_PageDown:
        if (composing && widget_get_state (WIDGET (chat.files), WST_VISIBLE) && !chat.thread_active)
            return send_message (chat.files, NULL, MSG_ACTION, command, NULL);
        return composing && widget_get_state (WIDGET (feed), WST_VISIBLE)
            ? send_message (feed, NULL, MSG_ACTION, command, NULL) : MSG_NOT_HANDLED;

    case CK_Left:
    case CK_Right:
        return widget_get_state (WIDGET (chat.list), WST_FOCUSED)
            ? chat_tree_turn (command == CK_Right) : MSG_NOT_HANDLED;

    default:
        return MSG_NOT_HANDLED;
    }
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
chat_callback (Widget *w, Widget *sender, widget_msg_t msg, int parm, void *data)
{
    switch (msg)
    {
    case MSG_DRAW:
        tty_setcolor (EDITOR_NORMAL_COLOR);
        tty_fill_region (w->rect.y, w->rect.x, w->rect.lines, w->rect.cols, ' ');
        chat_lines ();
        (void) dlg_default_callback (w, sender, msg, parm, data);
        chat_no_files ();
        chat_status ();
        return MSG_HANDLED;

    case MSG_CHANGED_FOCUS:
        widget_draw (w);
        return MSG_HANDLED;

    case MSG_IDLE:
    {
        g_autofree char *path = g_steal_pointer (&chat.show_path);

        widget_idle (w, FALSE);
        if (chat.notice != NULL)
        {
            const char *notice = chat.notice;

            chat.notice = NULL;
            message (D_ERROR, _ ("Channel"), "%s", notice);
        }
        if (path != NULL)
            chat_view_file (path);
        return MSG_HANDLED;
    }

    case MSG_RESIZE:
        (void) dlg_default_callback (w, sender, msg, parm, data);
        menubar_arrange (chat.menu);
        chat_layout ();
        return MSG_HANDLED;

    case MSG_NOTIFY:
        if (sender == WIDGET (chat.area))
        {
            const int previous = WIDGET (chat.area)->rect.lines;

            chat_layout ();
            if (previous != WIDGET (chat.area)->rect.lines)
                widget_draw (w);
            return MSG_HANDLED;
        }
        if (sender == WIDGET (chat.list))
        {
            const mctree_node_t *node = chat_tree_current ();
            channel_t *c = node != NULL ? node->data : NULL;

            // Opening a channel marks it read: do not open those a search passes.
            if (chat.list->search != NULL)
                return MSG_HANDLED;
            if (c != NULL && c != chat.channel)
            {
                chat_select_channel (c);
                widget_draw (w);
            }
            if (parm == CK_Enter)
                (void) chat_channel_action (chat.list);
            return MSG_HANDLED;
        }
        if (sender == WIDGET (chat.tabs))
        {
            chat_show_files (parm == 1);
            return MSG_HANDLED;
        }
        if (sender == WIDGET (chat.files))
        {
            const files_row_t *row = files_table_current (chat.files);

            if (parm == CK_Enter && row != NULL)
                chat_open_file (row->file_id);
            else if (chat.session != NULL && chat.showing_files
                     && table_get_current (chat.files) + 3 >= files_table_count ())
                mm_session_older (chat.session, chat.channel);
            return MSG_HANDLED;
        }
        if ((sender == WIDGET (chat.feed) || sender == WIDGET (chat.thread_feed))
            && parm == FEED_NOTIFY_FILE)
        {
            chat_open_file (data);
            return MSG_HANDLED;
        }
        if (sender == WIDGET (chat.feed))
        {
            if (data != NULL)
                chat_open_thread (data);
            else if (chat.session != NULL && !chat_showing_trace ())
                mm_session_older (chat.session, chat.channel);
            return MSG_HANDLED;
        }
        return MSG_NOT_HANDLED;

    case MSG_ACTION:
        if (sender == WIDGET (chat.keybar) || sender == WIDGET (chat.menu))
        {
            chat_resume ();
            return chat_execute (parm);
        }
        return dlg_default_callback (w, sender, msg, parm, data);

    case MSG_PASTE:
        return chat.showing_md || widget_get_state (WIDGET (chat.menu), WST_FOCUSED)
            ? MSG_HANDLED : send_message (chat.area, NULL, MSG_PASTE, parm, data);

    case MSG_KEY:
        chat_resume ();
        // The menu and the search in the list take every key.
        if (chat.list->search != NULL && parm == ESC_CHAR)
        {
            chat_find_cancel ();
            return MSG_HANDLED;
        }
        if (widget_get_state (WIDGET (chat.menu), WST_FOCUSED) || chat.list->search != NULL
            || chat.files->qs_active)
            return MSG_NOT_HANDLED;
        if (feed_search_text (chat_active_feed ()) != NULL && chat_search_key (parm))
            return MSG_HANDLED;
        {
            const long command = keybind_lookup_keymap_command (chat_map, parm);

            if (command == CK_Tab && chat.thread_id == NULL)
            {
                if (parm == '\t')
                    group_select_next_widget (GROUP (w));
                else
                    group_select_prev_widget (GROUP (w));
                return MSG_HANDLED;
            }
            // In the composer the keys copy and cut what is marked. A function key copies a
            // message anyway.
            if ((command == CK_Cut
                 || (command == CK_Copy && (parm < KEY_F (1) || parm > KEY_F (20))))
                && widget_get_state (WIDGET (chat.area), WST_FOCUSED))
                return send_message (chat.area, NULL, MSG_KEY,
                                     command == CK_Cut ? KEY_M_SHIFT | KEY_DC : KEY_M_CTRL | KEY_IC, NULL);
            // The key deletes text in the composer. A function key deletes a message anyway.
            if (command == CK_Delete && !widget_get_state (WIDGET (chat_active_feed ()), WST_FOCUSED)
                && (parm < KEY_F (1) || parm > KEY_F (20)))
                return MSG_NOT_HANDLED;
            // Typing in the tree looks for a channel.
            if (command == CK_IgnoreKey && parm > ' ' && parm < 256
                && widget_get_state (WIDGET (chat.list), WST_FOCUSED))
            {
                chat_find_channel ();
                return MSG_NOT_HANDLED;
            }
            return chat_execute (command);
        }

    default:
        return dlg_default_callback (w, sender, msg, parm, data);
    }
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

static lcback_ret_t
chat_channel_action (WListbox *list)
{
    (void) list;
    if (!chat_tree_toggle (chat_tree_current ()))
        widget_select (WIDGET (chat.area));
    return LISTBOX_CONT;
}

/* --------------------------------------------------------------------------------------------- */

static void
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

/* --------------------------------------------------------------------------------------------- */

static WButtonBar *
chat_keybar_new (WDialog *dialog)
{
    static const struct
    {
        long command;
        const char *label;
    } actions[] = {
        { CK_Menu, N_ ("Menu") },        { CK_Search, N_ ("Search") },
        { CK_Delete, N_ ("Delete") },
        { CK_Help, N_ ("Help") },        { CK_ChatThread, N_ ("Thread") },
        { CK_Edit, N_ ("Edit") },        { CK_ChatReply, N_ ("Reply") },
        { CK_ChatEmoji, N_ ("Emoji") },  { CK_ChatPreview, N_ ("MD") },
        { CK_Quit, N_ ("Quit") },
    };
    WButtonBar *bar = buttonbar_new ();

    for (int key = 1; key <= BUTTONBAR_LABELS_NUM; key++)
    {
        const long command = keybind_lookup_keymap_command (chat_map, KEY_F (key));

        for (guint i = 0; i < G_N_ELEMENTS (actions); i++)
            if (actions[i].command == command)
                buttonbar_set_label (bar, key, _(actions[i].label), chat_map, WIDGET (dialog));
    }
    return bar;
}

/* --------------------------------------------------------------------------------------------- */

void
chat_run (void)
{
    WGroup *g;
    g_autoptr (GPtrArray) hosts = servers_load ();

    chat.servers = g_ptr_array_new_with_free_func (chat_server_free);
    chat.merged = g_ptr_array_new ();
    for (guint i = 0; i < hosts->len; i++)
        (void) chat_server_add (g_ptr_array_index (hosts, i));
    chat_load_glyphs ();
    chat.channels = g_ptr_array_new_with_free_func (channel_free);
    chat.found = g_ptr_array_new_with_free_func (g_free);
    chat.attached = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                                           (GDestroyNotify) g_ptr_array_unref);
    attachment_clean_cache ();
    chat.edits = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, chat_edit_free);
    chat.thread_drafts = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
    if (chat.servers->len == 0)
    {
        chat_demo ();
        chat.channel = g_ptr_array_index (chat.channels, 0);
    }

    chat.composer_lines = AREA_LINES;
    chat.dlg = dlg_create (FALSE, 0, 0, 1, 1, WPOS_FULLSCREEN, FALSE, dialog_colors, chat_callback,
                           chat_mouse, NULL, NULL);
    g = GROUP (chat.dlg);
    chat.list = listbox_new (1, 0, 1, LIST_COLS, FALSE, chat_channel_action);
    WIDGET (chat.list)->get_colors = chat_tree_colors;
    chat.list_mouse = WIDGET (chat.list)->mouse_callback;
    WIDGET (chat.list)->mouse_callback = chat_tree_mouse;
    chat.feed = feed_new (1, LIST_COLS + 1, 1, 1);
    chat.thread_feed = feed_new (1, LIST_COLS + 1, 1, 1);
    chat.area = textarea_new (2, LIST_COLS + 1, AREA_LINES, 1, "");
    textarea_enable_scrollbar (chat.area);
    chat.preview = feed_new (2, LIST_COLS + 1, AREA_LINES, 1);
    chat.files = files_table_new ();
    WIDGET (chat.files)->get_colors = chat_tree_colors;
    chat.files_mouse = WIDGET (chat.files)->mouse_callback;
    WIDGET (chat.files)->mouse_callback = chat_files_click;
    widget_set_visibility (WIDGET (chat.files), FALSE);
    {
        const char *labels[] = { _ ("Messages"), _ ("Files"), NULL };

        chat.tabs = tabset_new_plain (0, 0, 1, labels);
    }
    tabset_set_transparent (chat.tabs, TRUE);
    // The panes keep the focus, and the letters are typed.
    widget_set_options (WIDGET (chat.tabs), WOP_SELECTABLE | WOP_WANT_HOTKEY, FALSE);
    WIDGET (chat.tabs)->get_colors = chat_tab_colors;
    chat.emoji_button = chat_button_new ("Emoji");
    chat.md_button = chat_button_new ("MD");
    chat.keybar = chat_keybar_new (chat.dlg);
    widget_set_visibility (WIDGET (chat.preview), FALSE);
    chat_load_colors ();
    textarea_set_placeholder (chat.area, _ ("Message"));
    chat.menu = chat_menu_add (chat.dlg);
    widget_want_tab (WIDGET (chat.dlg), TRUE);
    chat_tree_build ();
    group_add_widget (g, chat.list);
    group_add_widget (g, chat.feed);
    group_add_widget (g, chat.files);
    group_add_widget (g, chat.thread_feed);
    group_add_widget (g, chat.area);
    group_add_widget (g, chat.preview);
    group_add_widget (g, chat.tabs);
    group_add_widget (g, chat.emoji_button);
    group_add_widget (g, chat.md_button);
    group_add_widget (g, chat.list->bar);
    group_add_widget (g, feed_scrollbar (chat.feed));
    group_add_widget (g, feed_scrollbar (chat.thread_feed));
    group_add_widget (g, feed_scrollbar (chat.preview));
    group_add_widget (g, chat.keybar);
    chat_layout ();
    feed_set_posts (chat.feed, chat.channel != NULL ? chat.channel->posts : NULL);
    chat.channel_timer = -1;
    if (chat.servers->len != 0)
    {
#ifdef HAVE_SYS_TIMERFD_H
        chat.channel_timer = timerfd_create (CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
#endif
        if (chat.channel_timer >= 0)
            add_select_channel (chat.channel_timer, chat_load_channel, NULL);
        (void) notifier_start (chat_notice_clicked);
        for (guint i = 0; i < chat.servers->len; i++)
        {
            chat_server_t *server = g_ptr_array_index (chat.servers, i);

            chat_server_connect (server);
            if (chat.session == NULL)
                chat.session = server->session;
        }
        chat_show_feed ();
    }
    widget_select (WIDGET (chat.area));

    (void) dlg_run (chat.dlg);
    if (chat.channel_timer >= 0)
    {
        delete_select_channel (chat.channel_timer);
        close (chat.channel_timer);
    }
    notifier_done ();
    chat.session = NULL;
    g_ptr_array_unref (chat.servers);
    group_remove_widget (chat.list->bar);  // the list destroys it
    widget_destroy (WIDGET (chat.dlg));
    mctree_model_free (chat.tree);
    g_ptr_array_free (chat.channels, TRUE);
    g_free (chat.thread_id);
    g_free (chat.edit_id);
    g_free (chat.edit_draft);
    g_free (chat.saving_id);
    files_table_done ();
    g_free (chat.goto_id);
    g_free (chat.show_path);
    g_free (chat.open_path);
    g_ptr_array_unref (chat.found);
    g_ptr_array_unref (chat.merged);
    g_hash_table_unref (chat.edits);
    g_hash_table_unref (chat.attached);
    g_hash_table_unref (chat.thread_drafts);
    chat_free_glyphs ();
}

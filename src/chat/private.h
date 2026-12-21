/* turbomost: what the parts of the window of the chat share. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_CHAT_PRIVATE_H
#define TURBOMOST_CHAT_PRIVATE_H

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

#include "src/attachment.h"
#include "src/browser.h"
#include "src/emoji-picker.h"
#include "src/feed/feed.h"
#include "src/files-table.h"
#include "src/fuzzy.h"
#include "src/keymap.h"
#include "src/login.h"
#include "src/members-table.h"
#include "src/mm/session.h"
#include "src/notifier.h"
#include "src/notify-window.h"
#include "src/pick-window.h"
#include "src/picture-window.h"
#include "src/search-window.h"
#include "src/servers.h"
#include "src/skin-color.h"
#include "src/skin-picker.h"
#include "src/message-text.h"
#include "src/threads-list.h"
#include "src/sound.h"
#include "src/tray.h"

#include "src/chat/chat.h"
#include "src/chat/menu.h"

#define LIST_COLS  24
#define AREA_LINES 3
#define CHANNEL_LOAD_DELAY_MS 250
#define SOUND_SECTION "sounds"   // of the settings: the sounds of the channels
#define NOTIFY_SECTION "notify"  // of the settings: the rules of the channels
#define FILES_PAGES 10  // of history to look for files through at once

/* The tabs over the messages */
typedef enum
{
    CHAT_TAB_MESSAGES,
    CHAT_TAB_FILES,
    CHAT_TAB_MEMBERS,
} chat_tab_t;

/* The tabs over the threads */
enum
{
    CHAT_THREADS_UNREAD,
    CHAT_THREADS_ALL,
};

/* A place of the history of jumps: a channel, and a message in it or in a thread */
typedef struct
{
    char *channel;    // its key: the ID, or the name in the demo
    char *post_id;    // selected, NULL for none
    char *thread_id;  // open, NULL for none
} chat_place_t;

typedef enum
{
    CHAT_RESIZE_NONE,
    CHAT_RESIZE_COMPOSER,
    CHAT_RESIZE_TREE,
    CHAT_RESIZE_THREAD,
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
    gboolean threads;  // they are in the tree
} chat_server_t;

typedef struct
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
    int tree_cols;     // the rows of the tree are made for
    gboolean from_menu;  // the command being run was chosen in the menu, not by its key
    int thread_width;  // of the thread beside the channel, 0 for a third
    int resize_start;
    int resize_size;
    chat_resize_t resize;
    WFeed *feed;
    WFeed *thread_feed;
    gboolean thread_active;
    gboolean split_thread;
    char *click_post;   // the message of a click on the feed beside a thread, NULL for none
    gint64 click_time;
    int click_x, click_y;
    WTextArea *area;
    WFeed *preview;
    WButton *emoji_button;
    WButton *md_button;
    WButton *info_button; // on the frame of the channel, before its name
    WButton *thread_info_button; // on the frame of the thread, before its title
    WFeed *header;      // of the channel over its messages, Markdown as a message is
    char *header_text;  // that it shows, NULL for none
    gboolean header_hidden;  // as the user chose, kept in the settings
    int header_rows;    // the lines the header and the line under it take, 0 for none
    gint64 title_click_time;  // of a press on the top of the frame of the channel, 0 for none
    int title_click_x, title_click_y;
    dlg_colors_t button_colors;
    int title_color;
    int info_color;     // of the [i] of the channel
    int unread_color;   // of the count of messages not read before a channel
    int quiet_color;    // of the count of those not written to the user
    int status_colors[PERSON_STATUSES];
    int alert_color;    // of the name of a channel with an alert of its own
    gboolean showing_md;
    gboolean showing_log;
    WTabset *tabs;
    WTable *files;
    widget_mouse_cb_fn files_mouse;
    WTable *members;
    WThreads *threads;  // in place of the messages
    WTabset *thread_tabs;
    gboolean showing_threads;
    GPtrArray *demo_threads;  // thread_t, NULL for none
    WListbox *hints;    // what the composer may be completed with
    chat_tab_t tab;
    int files_pages;
    GPtrArray *found;  // mm_found_t of the demo
    char *open_path;   // a file to be opened when it comes
    const char *notice; // to be shown when the dialog is idle
    const char *notice_title;
    char *notice_text;  // of one made for it
    GPtrArray *demo_commands;  // command_t
    mm_session_t *pick; // where a channel or a person is looked for
    gboolean pick_people;
    char *show_path;   // a picture to be shown when the dialog is idle
    char *goto_id;     // a post to select when its thread is loaded
    char *link_url;    // of a message asked for, opened in the browser if it is not found
    char *link_post;   // its ID: an answer about another one is not for it
    GPtrArray *back;    // chat_place_t: where the jumps came from, the last one last
    GPtrArray *forward; // chat_place_t: where Back came from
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
    char *demo_kept_unread;  // the thread of the demo marked unread, not read until opened again
    GHashTable *thread_drafts;
    char *glyph_closed;
    char *glyph_open;
    char *glyph_direct;
    char *glyph_group;
    char *glyph_public;
    char *glyph_private;
    char *glyph_file;
    char *glyph_info;   // on the button of the channel, before its name
} chat_state_t;

/* The one window of the chat */
extern chat_state_t chat;

/* draw.c */
void chat_status (void);
void chat_no_rows (void);
void chat_lines (void);
void chat_layout (void);
WButton *chat_button_new (const char *text);
void chat_mouse (Widget *w, mouse_msg_t msg, mouse_event_t *event);
const int *chat_tab_colors (const Widget *w);
const int *chat_tree_colors (const Widget *w);
void chat_free_glyphs (void);
void chat_load_glyphs (void);
void chat_load_colors (void);
void chat_apply_skin (void);
WButtonBar *chat_keybar_new (WDialog *dialog);

/* tree.c */
mctree_node_t *chat_tree_current (void);
void chat_tree_refresh (const mctree_node_t *selected);
gboolean chat_tree_is_threads (const mctree_node_t *node, const chat_server_t **server);
const mctree_node_t *chat_tree_threads (const chat_server_t *server);
mctree_node_t *chat_tree_find (mctree_node_t *node, const channel_t *channel);
void chat_tree_build (void);
GPtrArray *chat_all_channels (void);
gboolean chat_tree_in_order (const mctree_node_t *node);
cb_ret_t chat_tree_turn (gboolean expand);
void chat_tree_collect (mctree_node_t *node, gboolean expand, GPtrArray *nodes);
void chat_find_channel (void);
void chat_find_cancel (void);
void chat_open_node (mctree_node_t *node);
void chat_next_unread (void);
void chat_pin (void);
lcback_ret_t chat_channel_action (WListbox *list);
void chat_tree_mouse (Widget *w, mouse_msg_t msg, mouse_event_t *event);

/* compose.c */
void chat_edit_free (gpointer data);
gboolean chat_edit_has_id (gpointer key, gpointer value, gpointer id);
gboolean chat_saving_edit (void);
void chat_finish_edit (void);
gboolean chat_own_post (const post_t *post);
gboolean chat_begin_edit (const post_t *selected, gboolean require_empty);
GPtrArray *chat_attached (void);
void chat_send (void);
void chat_command_failed (channel_t *channel, const char *root_id, const char *text, gboolean unknown);
const char *chat_composer_key (void);
void chat_save_draft (void);
void chat_restore_draft (void);
void chat_focus_composer (gboolean thread);
void chat_set_thread (const char *root_id);
/* FALSE if the reaction was not asked for */
gboolean chat_react (WFeed *feed, const char *name);
post_t *chat_find_post (const char *id);
void chat_open_thread (const post_t *post);
void chat_toggle_md (void);
void chat_pick_emoji (void);
/* A picture just attached, shown for a moment over the composer at the right; gone at a key, a
   click on it or after a few seconds */
void chat_pasted_show (const post_file_t *file);
void chat_pasted_hide (void);
void chat_pasted_stop (void);
void chat_channel_info (void);
void chat_thread_info (void);
void chat_edit_header (void);
char *chat_edit_text (const char *title, const char *caption, const char *text);
void chat_toggle_header (void);
void chat_reply (WFeed *feed);
void chat_attach_file (void);
void chat_paste (void);

/* servers.c */
gboolean chat_many_servers (void);
chat_server_t *chat_server_of_session (const mm_session_t *session);
mm_session_t *chat_session_of_channel (const channel_t *channel);
mm_session_t *chat_log_session (void);
void chat_toggle_log (void);
void chat_resume (void);
void chat_server_connect (chat_server_t *server);
void chat_server_free (gpointer data);
chat_server_t *chat_server_add (const char *host);
void chat_sign_in (void);
void chat_remove_server (void);
void chat_join (gboolean people);
void chat_new_channel (void);
void chat_leave (void);

/* notify.c */
notify_t chat_common_rule (void);
void chat_update_channels (chat_server_t *server);
gint64 chat_personal_count (const channel_t *channel);
const char *chat_count_glyph (gint64 count);
const char *chat_quiet_count_glyph (gint64 count);
void chat_show_unread (void);
void chat_title_begin (void);
void chat_title_end (void);
void chat_notice_clicked (const char *key);
void chat_notice (const channel_t *channel, const mm_notice_t *notice);
void chat_notify_rules (void);

/* files.c */
void chat_files_click (Widget *w, mouse_msg_t msg, mouse_event_t *event);
void chat_files_older (void);
void chat_files_update (void);
void chat_view_file (const char *path);
/* Open a file: one that only the viewer in the terminal shows, viewed or saved as @ask asks, or
   viewed with no question */
void chat_open_file (const char *file_id, gboolean ask);

gboolean chat_tree_is_scheduled (const mctree_node_t *node, const chat_server_t **server);
/* scheduled.c */
/* A time to come asked for, with @button to take it; 0 for Cancel */
gint64 chat_when_dialog (const char *title, const char *button, gint64 initial_ms);
gboolean chat_schedule (const chat_server_t *server, channel_t *channel, const char *text, const char *root_id,
                        const GPtrArray *files);
/* Those kept here read again, their timer set and the tree drawn with them */
void chat_scheduled_refresh (void);
/* The list open, if any, shows them as they are now */
void chat_scheduled_changed (void);
void chat_scheduled_tick (void);
void chat_scheduled_stop (void);
/* Of a server, those of the server and those kept here; @errors tells whether one could not go */
guint chat_scheduled_count (const chat_server_t *server, gboolean *errors);
/* The list, of one server or of all for NULL */
void chat_scheduled_window (const chat_server_t *server);
gboolean chat_scheduled_quit_ok (void);
void chat_scheduled_late (void);
/* compose.c */
void chat_send_later (void);
void chat_take_prepared (void);
void chat_schedule_failed (channel_t *channel, const char *root_id, const char *text, const GPtrArray *files);
void chat_open_selected_file (void);
void chat_go_to_file_post (void);

/* presence.c */
person_status_t chat_channel_status (const channel_t *channel);
const char *chat_status_glyph (person_status_t status);
const char *chat_status_name (person_status_t status);
void chat_status_load_colors (void);
void chat_members_statuses (void);
void chat_load_statuses (void);
void chat_statuses_changed (void);
char *chat_typing_text (const char *root_id);
gboolean chat_typing_changed (void);
void chat_typed (void);
void chat_my_status (void);
void chat_presence_start (void);
void chat_presence_stop (void);

/* threads.c */
const GPtrArray *chat_threads_of (const chat_server_t *server);
void chat_threads_count (const chat_server_t *server, gint64 *unread, gint64 *mentions);
void chat_threads_update (void);
gboolean chat_threads_empty (void);
void chat_show_threads (const chat_server_t *server);
void chat_go_to_threads (void);
void chat_open_current_thread (void);
void chat_threads_left (void);
void chat_thread_seen (gboolean again);
void chat_threads_changed (chat_server_t *server);
void chat_follow_thread (void);
void chat_follow_root (const char *root, channel_t *channel);
void chat_thread_mark_unread (const char *root, channel_t *channel);
void chat_save_thread (const char *root, channel_t *channel);
gint64 chat_thread_last_reply (const char *id);
void chat_demo_threads (void);

/* hints.c */
void chat_hints_new (WGroup *g);
void chat_hints_done (void);
void chat_hints_load_colors (void);
void chat_hints_update (void);
/* What the list is made of has come */
void chat_hints_again (void);
void chat_hints_hide (void);
void chat_hints_redraw (void);
gboolean chat_hints_key (int key);

/* members.c */
void chat_members_update (void);
void chat_members_changed (const channel_t *channel);
void chat_open_member (void);

/* links.c */
gboolean chat_open_post (channel_t *channel, const char *id, const char *root_id);
void chat_open_link (const char *url);
void chat_go_to_address (const chat_server_t *server, const char *address);
void chat_link_located (const chat_server_t *server);
void chat_place_free (gpointer data);
void chat_remember_place (void);
void chat_history_step (int direction);

/* search.c */
void chat_demo (void);
void chat_go_to_post (const char *id, const char *root_id);
void chat_search_all (const char *text);
void chat_mentions (void);
/* What mentions the user, as the server shown knows it now, highlighted in the feeds */
void chat_feed_mentions (void);
void chat_pinned_posts (void);
void chat_saved_posts (void);
void chat_pin_post (void);
void chat_save_post (const post_t *post);
void chat_search (void);
gboolean chat_search_key (int key);

/* chat.c */
WFeed *chat_active_feed (void);
void chat_show_tab (chat_tab_t tab);
gboolean chat_showing_trace (void);
void chat_show_feed (void);
void chat_select_channel (channel_t *channel);
const post_t *chat_selected_post (void);
void chat_leave_deleted_thread (void);
void chat_save_config (void);

#endif

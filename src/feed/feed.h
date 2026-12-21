/* turbomost: a Mattermost client on the widgets of bluerig.  GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_FEED_H
#define TURBOMOST_FEED_H

#include "lib/global.h"
#include "lib/widget.h"
#include "lib/widget/scrollbar.h"

#include "src/model.h"

/* MSG_NOTIFY of the feed: with no parameter the data is a post to be opened, or NULL for older
   posts to be loaded; with this one it is the ID of a file clicked. */
#define FEED_NOTIFY_FILE 1
/* The data is the text just selected with the mouse, to be copied. */
#define FEED_NOTIFY_COPY 2
/* The data is the address of a link clicked; the feed opens it in the browser unless the owner
   takes it. */
#define FEED_NOTIFY_LINK 3

/* The post selected is to have a reaction: the data is the name of one it has, to be added or taken
   away, or "" for one to be chosen. */
#define FEED_NOTIFY_REACT 4

/* It was scrolled: other messages may be seen. */
#define FEED_NOTIFY_SCROLL 5

/* The feed of a channel: posts of any height, wrapped to the width, the newest at the bottom */
typedef struct WFeed WFeed;

WFeed *feed_new (int y, int x, int lines, int cols);
/* The bar is not in the feed: its owner adds it to the group after the feed. */
WScrollBar *feed_scrollbar (WFeed *f);
/* The bar on the frame right of the feed, as a list has it, and not in the last column of the feed */
void feed_set_bar_on_frame (WFeed *f, gboolean on_frame);
/* The time of the last message on the screen that is on the server, 0 for none */
gint64 feed_seen_until (const WFeed *f);
const post_t *feed_selected_post (const WFeed *f);
/* The text selected with the mouse, as in an editor: the rows of a paragraph joined again;
   NULL for none */
char *feed_selected_text (const WFeed *f);
/* Take the text selected away; FALSE if there was none */
gboolean feed_clear_selection (WFeed *f);
/* The messages after @since_ms are not read: a line over the first of them, which the feed
   shows as they come; 0 for no line */
void feed_set_new_since (WFeed *f, gint64 since_ms);
/* What mentions the user, as @name and the words of the settings, highlighted in the messages;
   @first is found as it is written. NULL for none */
void feed_set_mentions (WFeed *f, const GPtrArray *words, const char *first);
/* Show the line over the first message not read; FALSE if there is none */
gboolean feed_show_new (WFeed *f);
/* The first row shown, to be shown again when the height of the feed has changed */
int feed_top (const WFeed *f);
void feed_set_top (WFeed *f, int top);
/* Select the message at a place; NULL if there is none */
const post_t *feed_select_at (WFeed *f, int x, int y);
gboolean feed_select_last_visible (WFeed *f);
/* Select a post and scroll to it. FALSE if it is not in the feed. */
gboolean feed_show_post (WFeed *f, const char *id);
/* A search in the posts of the feed, from the newest one. A key is a byte of a character or a
   backspace; a step is -1 to an older match and 1 to a newer one. */
void feed_search_start (WFeed *f);
void feed_search_key (WFeed *f, int key);
void feed_search_step (WFeed *f, int direction);
void feed_search_stop (WFeed *f, gboolean restore);
const char *feed_search_text (const WFeed *f);  // NULL if there is no search
gboolean feed_search_found (const WFeed *f);
void feed_hover (WFeed *f, int x, int y);
const char *feed_link_at (const WFeed *f, int x, int y);
gboolean feed_reply_hit (const WFeed *f, int x, int y);
/* Take the colors and the characters of the skin loaded now */
void feed_apply_skin (WFeed *f);
void feed_set_preview (WFeed *f, const char *text);
/* The lines what it shows takes at its width now */
int feed_rows (const WFeed *f);
void feed_set_thread (WFeed *f, const char *root_id);
/* Show @posts (post_t), which stay the caller's, from the newest */
void feed_set_posts (WFeed *f, const GPtrArray *posts);
/* @posts have grown: a view at the bottom stays at the bottom, another where it is */
void feed_changed (WFeed *f);
/* Older posts were inserted: preserve the visible message. */
void feed_history_changed (WFeed *f);

#endif

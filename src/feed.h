/* turbomost: a Mattermost client on the widgets of bluerig.  GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_FEED_H
#define TURBOMOST_FEED_H

#include "lib/global.h"
#include "lib/widget.h"
#include "lib/widget/scrollbar.h"

#include "model.h"

/* The feed of a channel: posts of any height, wrapped to the width, the newest at the bottom */
typedef struct WFeed WFeed;

WFeed *feed_new (int y, int x, int lines, int cols);
/* The bar is not in the feed: its owner adds it to the group after the feed. */
WScrollBar *feed_scrollbar (WFeed *f);
/* Draw the bar on the frame, the column right of the feed */
void feed_set_bar_on_frame (WFeed *f, gboolean on_frame);
void feed_set_bar_color (WFeed *f, int color);
const post_t *feed_selected_post (const WFeed *f);
void feed_select_at (WFeed *f, int y);
gboolean feed_select_last_visible (WFeed *f);
void feed_hover (WFeed *f, int x, int y);
const char *feed_link_at (const WFeed *f, int x, int y);
gboolean feed_reply_hit (const WFeed *f, int x, int y);
void feed_set_preview (WFeed *f, const char *text);
void feed_set_thread (WFeed *f, const char *root_id);
/* Show @posts (post_t), which stay the caller's, from the newest */
void feed_set_posts (WFeed *f, const GPtrArray *posts);
/* @posts have grown: a view at the bottom stays at the bottom, another where it is */
void feed_changed (WFeed *f);
/* Older posts were inserted: preserve the visible message. */
void feed_history_changed (WFeed *f);

#endif

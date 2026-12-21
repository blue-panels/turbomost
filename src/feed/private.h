/* turbomost: what the parts of the feed share. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_FEED_PRIVATE_H
#define TURBOMOST_FEED_PRIVATE_H

#include <limits.h>
#include <string.h>

#include "lib/global.h"
#include "lib/skin.h"
#include "lib/strutil.h"
#include "lib/tty/key.h"
#include "lib/tty/tty.h"
#include "lib/widget.h"
#include "lib/widget/quicksearch.h"
#include "lib/widget/scrollbar.h"

#include "src/browser.h"
#include "src/emoji-names.h"
#include "src/message-text.h"
#include "src/feed/feed.h"
#include "src/fuzzy.h"
#include "src/keymap.h"
#include "src/skin-color.h"

/* No link of a message begins so: those have http and https only. */
#define FEED_FILE_PREFIX "file-id:"
/* The row that opens and closes the long attachments of a post */
#define FEED_MORE_PREFIX "more:"
/* The reactions, with the name of each, and the + after them with none */
#define FEED_REACT_PREFIX "react:"

typedef enum
{
    ROW_BLANK,
    ROW_DAY,
    ROW_NEW,  // the line over the first message not read
    ROW_HEAD,
    ROW_TEXT
} row_kind_t;

typedef enum
{
    FEED_PLAIN,
    FEED_BOLD,
    FEED_ITALIC,
    FEED_CODE,
    FEED_LINK,
    FEED_QUOTE,
    FEED_REPLY,
    FEED_MENTION,  // of the user
    FEED_STYLE_COUNT,
} feed_style_t;

/* What is between a row and the one before when the text is copied */
typedef enum
{
    FEED_JOIN_LINE,   // a new line
    FEED_JOIN_SPACE,  // wrapped at a space
    FEED_JOIN_WORD,   // wrapped in a word, as code is
} feed_join_t;

/* A place in the text of the rows: the row and the byte of the character there */
typedef struct
{
    int row;
    int offset;
} feed_point_t;

/* A place that outlives the rows: the post and the row from its first one */
typedef struct
{
    const post_t *post;  // NULL for a row counted from the end
    int row;
    int offset;
} feed_place_t;

typedef struct
{
    gsize first, end;
    char *target;
    char *copy;  // a GRefString: what a copy takes in place of the text shown, NULL for that text
} feed_link_t;

typedef struct row
{
    row_kind_t kind;
    char *text;
    char *time;  // of ROW_HEAD
    char *marks; // of ROW_HEAD, at its right: pinned, saved; NULL for none
    GArray *links;
    guint8 *styles;  // one style per UTF-8 byte of a formatted text row
    const post_t *post;
    int text_row;
    int join;  // how it goes on from the row before: one of feed_join_t
    int bar_color;  // of the frame before the text, -1 for that of its style
    struct row *offer;         // at its right the reactions the post can be given with a click
    gboolean quick;            // the row is there for them alone
    gboolean took_gap;         // in place of the empty row after the post
    gboolean after_reactions;  // the replies and the state of the sending
    gboolean preview;          // of the page of a link, which the search does not look in
    int lead;  // bytes of a frame before the text, which a wrapped row does not copy
} row_t;

struct WFeed
{
    Widget widget;
    const GPtrArray *posts;
    post_t *preview;
    char *root_id;
    char *selected_id;
    feed_point_t drag_from, drag_to;  // the text selected with the mouse, both ends in
    gboolean dragged;                 // something is selected so
    int rows_width;                   // the width the rows are made for
    int drag_color;
    gint64 new_since;  // the messages after this are not read, 0 for no line
    gboolean new_jump; // the feed is to show the line as it comes
    int new_color;
    int selection_color;
    int name_color;
    int time_color;
    int found_color;
    int search_color;
    GPtrArray *rows;  // row_t, made for the width
    GHashTable *opened;  // the IDs of the posts whose long attachments are shown whole
    int top;
    gboolean held;  // above its end for a moment, for a message to stay under the mouse
    WScrollBar *bar;
    gboolean bar_on_frame;  // the column after the feed, on its frame
    int hover_x, hover_y;
    int click_x, click_y;  // of the click before
    enum { CLICK_NOTHING, CLICK_TEXT, CLICK_LINK, CLICK_REACTION } click_on;
    gboolean pressed;      // a button is down, the drag may begin
    gboolean drag_lost;    // the rows where the drag began have changed
    int reply_hover_color;
    char *selected_char;
    char *pinned_char;  // under a message pinned to its channel
    char **mention_words; // what mentions the user, highlighted in the text; NULL for none
    char *mention_first;  // of them, the one found as it is written
    char *saved_char;   // under one the user saved
    char *bullet_char;
    char *file_char;
    GString *search;
    char search_ch[MB_LEN_MAX];
    int search_len;
    fuzzy_t *fuzzy;
    gboolean search_exact;
    guint search_match, search_count;  // from 1, the newest first; 0 for none
    int search_top;
    char *search_selected;
    char quote_char[7];  // a UTF-8 character of the frames
    GRegex *markdown_inline;
    int markdown_colors[FEED_STYLE_COUNT];
};

/* feed.c */
int feed_max_top (const WFeed *f);
int feed_row_x (const row_t *row, int cols);
void feed_layout (WFeed *f);

/* The row at the top of the feed, to be there again when the rows change */
typedef struct
{
    const post_t *post;  // compared only: it may be gone
    int text_row;
    gboolean after_reactions;  // the number is from the first such row
    int offset;  // of it from the top
} feed_anchor_t;

feed_anchor_t feed_anchor (const WFeed *f);
void feed_to_anchor (WFeed *f, const feed_anchor_t *anchor);

/* markdown.c */
void row_free (gpointer data);
row_t *feed_row (WFeed *f, row_kind_t kind, char *text, char *time);
void feed_wrap_styled (WFeed *f, const char *line, const guint8 *styles, const GArray *links, gboolean code, int width, const post_t *post, int *text_row);
GArray *feed_links_new (void);
/* Text of a message with no control characters in it */
char *feed_clean (const char *text);
/* Whether an address may be opened: the web only */
gboolean feed_http_url (const char *target);
/* Markdown; @key names the text for the cache of those drawn */
void feed_markdown (WFeed *f, const char *key, const char *markdown, int width, const post_t *post, int *text_row);
/* A bar before each of the rows made from @first on; -1 for the color of a quote */
void feed_bar_rows (WFeed *f, guint first, const char *bar_char, int color);
void feed_wrap (WFeed *f, const char *line, int width, const post_t *post, int *text_row);
void feed_post_files (WFeed *f, const post_t *post, int width, int *text_row);
void feed_post_text (WFeed *f, const post_t *post, int width, int *text_row);
void feed_post_quote (WFeed *f, const post_t *post, int width, int *text_row);

/* attachment.c */
void feed_post_attachments (WFeed *f, const post_t *post, int width, int *text_row);
/* Show the long attachments of a post whole, or the beginning of them again */
void feed_toggle_post (WFeed *f, const post_t *post);

/* react.c */
void feed_post_reactions (WFeed *f, const post_t *post, int width, int *text_row);
/* The post selected alone has the row of the reactions to be given */
void feed_update_quick (WFeed *f);
/* The column where the offer of a row begins */
int feed_offer_x (const row_t *row, int cols);

/* select.c */
/* The column after the text of a row */
int feed_row_end (const WFeed *f, const row_t *row);
feed_point_t feed_point_at (const WFeed *f, int x, int y);
void feed_draw_drag (const WFeed *f, const row_t *row, int index, int y);
feed_place_t feed_place_of (const WFeed *f, feed_point_t point);
gboolean feed_point_of (const WFeed *f, const feed_place_t *place, feed_point_t *point);

/* search.c */
void feed_draw_matches (const WFeed *f, const row_t *row, int y, int width);
void feed_draw_search (const WFeed *f);

#endif

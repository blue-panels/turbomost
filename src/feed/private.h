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
#include "src/feed/feed.h"
#include "src/fuzzy.h"
#include "src/keymap.h"
#include "src/skin-color.h"

/* No link of a message begins so: those have http and https only. */
#define FEED_FILE_PREFIX "file-id:"

typedef enum
{
    ROW_BLANK,
    ROW_DAY,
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
    FEED_STYLE_COUNT,
} feed_style_t;

typedef struct
{
    gsize first, end;
    char *target;
} feed_link_t;

typedef struct
{
    row_kind_t kind;
    char *text;
    char *time;  // of ROW_HEAD
    GArray *links;
    guint8 *styles;  // one style per UTF-8 byte of a formatted text row
    const post_t *post;
    int text_row;
} row_t;

struct WFeed
{
    Widget widget;
    const GPtrArray *posts;
    post_t *preview;
    char *root_id;
    char *selected_id;
    int selection_color;
    int name_color;
    int time_color;
    int found_color;
    int search_color;
    GPtrArray *rows;  // row_t, made for the width
    int top;
    WScrollBar *bar;
    int hover_x, hover_y;
    int reply_hover_color;
    char *selected_char;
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

/* markdown.c */
void row_free (gpointer data);
row_t *feed_row (WFeed *f, row_kind_t kind, char *text, char *time);
void feed_wrap_styled (WFeed *f, const char *line, const guint8 *styles, const GArray *links, gboolean code, int width, const post_t *post, int *text_row);
void feed_wrap (WFeed *f, const char *line, int width, const post_t *post, int *text_row);
void feed_post_files (WFeed *f, const post_t *post, int width, int *text_row);
void feed_post_text (WFeed *f, const post_t *post, int width, int *text_row);

/* search.c */
void feed_draw_matches (const WFeed *f, const row_t *row, int y, int width);
void feed_draw_search (const WFeed *f);

#endif

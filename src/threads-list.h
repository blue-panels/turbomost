/* turbomost: the list of the threads followed. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_THREADS_LIST_H
#define TURBOMOST_THREADS_LIST_H

#include "lib/global.h"
#include "lib/widget.h"
#include "lib/widget/scrollbar.h"

/* A thread, two lines of the list */
typedef struct
{
    char *id;
    char *mark;     // the count of what is not read, NULL for none
    char *channel;  // NULL for a direct channel with the author
    char *author;   // of the first message
    char *text;     // which this is
    char *time;     // of the last reply
    char *people;   // who replied
    char *replies;  // how many
} threads_row_t;

typedef struct WThreads WThreads;

/* MSG_NOTIFY with CK_Enter tells the owner that the thread selected is to be opened. */
WThreads *threads_list_new (void);
/* The bar is not in the list: its owner adds it to the group after the list. */
WScrollBar *threads_list_scrollbar (WThreads *list);
/* The bar on the frame between two panes, not in the last column of the list */
void threads_list_set_bar_on_frame (WThreads *list, gboolean on_frame);
/* Show @rows (threads_row_t), which become the list's; the thread selected stays so */
void threads_list_set (WThreads *list, GPtrArray *rows);
/* The ID of the thread selected, NULL for none */
const char *threads_list_current (const WThreads *list);
void threads_list_apply_skin (WThreads *list, int mark_color);
threads_row_t *threads_row_new (const char *id);
void threads_row_free (gpointer row);

#endif

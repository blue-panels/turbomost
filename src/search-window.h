/* turbomost: search in all channels. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_SEARCH_WINDOW_H
#define TURBOMOST_SEARCH_WINDOW_H

#include "src/mm/session.h"

typedef struct
{
    void (*start) (const char *terms);
    const GPtrArray *(*found) (gboolean *busy);  // mm_found_t
    const char *title;  // NULL for the search of all channels, which has a line to type the words in;
                        // else a list of what start ("") finds, as the mentions
    guint (*not_asked) (void);  // the servers not asked or not all answered, NULL for none to tell
    gboolean (*unread) (const mm_found_t *found);  // marked so in the list; NULL for no marks
    const char *nothing;  // the footer of a list with a title that is empty
} search_source_t;

/* Returns the post chosen, which stays the source's until the next search, or NULL. */
const mm_found_t *search_window_run (const char *text, const search_source_t *source);
/* What the source has found changed. Does nothing unless the window is open. */
void search_window_update (void);
/* What is read has changed: the marks of a list that has them are made again. */
void search_window_marks_changed (void);

#endif

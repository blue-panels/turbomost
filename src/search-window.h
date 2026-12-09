/* turbomost: search in all channels. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_SEARCH_WINDOW_H
#define TURBOMOST_SEARCH_WINDOW_H

#include "src/mm/session.h"

typedef struct
{
    void (*start) (const char *terms);
    const GPtrArray *(*found) (gboolean *busy);  // mm_found_t
} search_source_t;

/* Returns the post chosen, which stays the source's until the next search, or NULL. */
const mm_found_t *search_window_run (const char *text, const search_source_t *source);
/* What the source has found changed. Does nothing unless the window is open. */
void search_window_update (void);

#endif

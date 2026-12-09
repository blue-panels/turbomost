/* turbomost: the choice of a channel or a person. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_PICK_WINDOW_H
#define TURBOMOST_PICK_WINDOW_H

#include "src/mm/session.h"

typedef struct
{
    void (*start) (const char *term);            // after every key that changes it
    const GPtrArray *(*found) (gboolean *busy);  // mm_choice_t
} pick_source_t;

/* Returns the ID of what was chosen, or NULL. */
char *pick_window_run (const char *title, const char *hint, const pick_source_t *source);
/* What the source has found changed. Does nothing unless the window is open. */
void pick_window_update (void);

#endif

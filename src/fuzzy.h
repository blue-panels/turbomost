/* turbomost: fuzzy search in the text of messages. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_FUZZY_H
#define TURBOMOST_FUZZY_H

#include "lib/global.h"

typedef enum
{
    FUZZY_NONE,
    FUZZY_SIMILAR,  // each word of the query is like a word of the text
    FUZZY_EXACT,    // the text has the query as it is, in any case
} fuzzy_match_t;

typedef struct fuzzy_t fuzzy_t;

fuzzy_t *fuzzy_new (const char *query);
void fuzzy_free (fuzzy_t *fuzzy);
G_DEFINE_AUTOPTR_CLEANUP_FUNC (fuzzy_t, fuzzy_free)

/* The text must be valid UTF-8. */
fuzzy_match_t fuzzy_match (const fuzzy_t *fuzzy, const char *text);
/* The next part of the text to be marked, at *end or after it; *end is the text at first. */
gboolean fuzzy_next (const fuzzy_t *fuzzy, const char **start, const char **end);

#endif

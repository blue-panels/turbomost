/* turbomost: whether a text mentions someone, as the server finds mentions. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_MENTIONS_H
#define TURBOMOST_MENTIONS_H

#include "lib/global.h"

/* Whether @text mentions @word, as the server notifies: @name with no more letters of a name after
   it, a word of the settings as a whole word; the letters in any case, or with @exact as they are,
   as the first name is */
gboolean mentions_in_text (const char *text, const char *word, gboolean exact);
/* A text prepared to look for several words in it: folded once. NULL for one not in UTF-8 */
typedef struct mentions_text mentions_text_t;
mentions_text_t *mentions_text_new (const char *text);
void mentions_text_free (mentions_text_t *t);
G_DEFINE_AUTOPTR_CLEANUP_FUNC (mentions_text_t, mentions_text_free)
gboolean mentions_find_in (const mentions_text_t *t, const char *word, gboolean exact, gsize from,
                           gsize *start, gsize *end);
/* The same, from the byte @from on: where the first mention is, in bytes, @start to @end. A word of
   the settings after @ takes the @ in, which may be just before @from. */
gboolean mentions_find (const char *text, const char *word, gboolean exact, gsize from, gsize *start,
                        gsize *end);

#endif

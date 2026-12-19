/* turbomost: whether a text mentions someone, as the server finds mentions. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_MENTIONS_H
#define TURBOMOST_MENTIONS_H

#include "lib/global.h"

/* Whether @text mentions @word, as the server notifies: @name with no more letters of a name after
   it, a word of the settings as a whole word; the letters in any case, or with @exact as they are,
   as the first name is */
gboolean mentions_in_text (const char *text, const char *word, gboolean exact);

#endif

/* turbomost: the emoji by the names Mattermost gives them. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_EMOJI_NAMES_H
#define TURBOMOST_EMOJI_NAMES_H

#include "lib/global.h"

/* The character of an emoji named as in Mattermost ("+1", "smile"); NULL for one not known, a
   custom emoji of the server among them */
const char *emoji_by_name (const char *name);
/* The names of the table one by one, from 0: the name, its emoji in @symbol; NULL past the end */
const char *emoji_name_at (gsize index, const char **symbol);

#endif

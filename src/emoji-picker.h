/* turbomost: emoji picker. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_EMOJI_PICKER_H
#define TURBOMOST_EMOJI_PICKER_H

#include "lib/widget/rect.h"

/* The emoji chosen, NULL for none; what Mattermost calls it in @name, which may be NULL */
const char *emoji_picker_run (const WRect *composer, const char **name);

#endif

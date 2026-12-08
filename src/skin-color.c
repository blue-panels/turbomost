/* turbomost: colors of the chat in the skin. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "lib/global.h"
#include "lib/skin.h"
#include "lib/tty/color.h"

#include "skin-color.h"

/* --------------------------------------------------------------------------------------------- */

int
skin_color (const char *name, int fallback)
{
    return mc_skin_color_is_set ("editor", name) ? mc_skin_color_get ("editor", name) : fallback;
}

/* --------------------------------------------------------------------------------------------- */

int
skin_color_on_plain (const char *name, int letters)
{
    const int color = skin_color (name, -1);
    const int composed = color >= 0
        ? color : tty_color_pair_compose (letters, EDITOR_NORMAL_COLOR, NULL, FALSE);

    return composed >= 0 ? composed : EDITOR_NORMAL_COLOR;
}

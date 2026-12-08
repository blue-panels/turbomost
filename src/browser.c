/* turbomost: opening links in the browser. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "browser.h"

/* --------------------------------------------------------------------------------------------- */

gboolean
browser_open (const char *url)
{
    char command[] = "xdg-open";
    g_autofree char *target = g_strdup (url);
    char *argv[] = { command, target, NULL };

    return g_spawn_async (NULL, argv, NULL,
                          G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL
                              | G_SPAWN_STDERR_TO_DEV_NULL,
                          NULL, NULL, NULL, NULL);
}

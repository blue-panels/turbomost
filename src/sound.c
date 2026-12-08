/* turbomost: the sound of a notification. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <string.h>

#include "sound.h"

/* --------------------------------------------------------------------------------------------- */

gboolean
sound_play (const char *sound, GPid *pid)
{
    char player[] = "canberra-gtk-play";
    char id[] = "--id=message-new-instant";
    g_autofree char *file = *sound != '\0' ? g_strconcat ("--file=", sound, (char *) NULL) : NULL;
    char *argv[] = { player, file != NULL ? file : id, NULL };

    if (strcmp (sound, SOUND_NONE) == 0)
        return TRUE;
    return g_spawn_async (NULL, argv, NULL,
                          G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL
                          | G_SPAWN_STDERR_TO_DEV_NULL
                          | (pid != NULL ? G_SPAWN_DO_NOT_REAP_CHILD : 0), NULL, NULL, pid, NULL);
}

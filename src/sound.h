/* turbomost: the sound of a notification. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_SOUND_H
#define TURBOMOST_SOUND_H

#include "lib/global.h"

/* A sound is the path of a file, "" for the usual sound of a message or SOUND_NONE. */
#define SOUND_NONE "none"

/* FALSE if it cannot be played. Nothing is played well. The process is the caller's to reap
   unless pid is NULL. */
gboolean sound_play (const char *sound, GPid *pid);

#endif

/* turbomost: the choice of a sound. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_SOUND_PICKER_H
#define TURBOMOST_SOUND_PICKER_H

#include "lib/global.h"

/* The sound chosen, as in sound.h, or NULL if cancelled. The first line, which is "", has this
   label and is heard as the usual sound. */
char *sound_picker_run (const char *current, const char *label, const char *usual);
/* What to call a sound */
char *sound_label (const char *sound);

#endif

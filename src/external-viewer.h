/* turbomost: a viewer of files run in the terminal of the program. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_EXTERNAL_VIEWER_H
#define TURBOMOST_EXTERNAL_VIEWER_H

#include "lib/global.h"

/* Whether there is a viewer for the file: the one of the settings, else mcommander, else less
   for text. Pictures, sound and video are not for it. */
gboolean external_viewer_takes (const char *path);
/* Show the file in it, the screen of the program given to it until it ends. FALSE if it did not run. */
gboolean external_viewer_run (const char *path);

#endif

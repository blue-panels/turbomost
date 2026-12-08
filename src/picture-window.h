/* turbomost: a picture in a window of the terminal. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_PICTURE_WINDOW_H
#define TURBOMOST_PICTURE_WINDOW_H

#include "lib/global.h"

/* Show the picture until a key or a click. FALSE if it cannot be shown here, or if the user asks
   for another program to show it. */
gboolean picture_window_run (const char *path);

#endif

/* turbomost: a picture in a window of the terminal. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_PICTURE_WINDOW_H
#define TURBOMOST_PICTURE_WINDOW_H

#include "lib/global.h"
#include "lib/tty/picture.h"

/* The path of the picture before this one (-1) or after it (1), NULL for none. It may be on its way:
   picture_window_arrived () tells that it is here. */
typedef char *(*picture_step_fn) (int direction, gboolean *here);

/* Show the picture until a key or a click; with a step the arrows go to other pictures. Returns the
   path of a picture for another program to show: the user asks for it, or the terminal cannot. */
char *picture_window_run (const char *path, picture_step_fn step);
/* A file has come. FALSE if no picture is shown now. */
gboolean picture_window_arrived (const char *path);
/* A small picture of the file at @path, at most @max_cols by @max_lines cells, its size in them;
   NULL if the terminal draws no pictures or it cannot be made */
mc_picture_t *picture_thumbnail (const char *path, int max_cols, int max_lines, int *cols, int *lines);

#endif

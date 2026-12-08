/* turbomost: colors of the chat in the skin. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_SKIN_COLOR_H
#define TURBOMOST_SKIN_COLOR_H

/* A color of the section [editor], or the fallback if the skin does not set it */
int skin_color (const char *name, int fallback);
/* The same for a color whose fallback is the letters of another one on the plain background */
int skin_color_on_plain (const char *name, int letters);

#endif

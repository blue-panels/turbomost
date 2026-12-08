/* turbomost: choosing a skin. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_SKIN_PICKER_H
#define TURBOMOST_SKIN_PICKER_H

/* Calls apply each time another skin is loaded, before the screen is drawn with it. */
void skin_picker_run (void (*apply) (void));

#endif

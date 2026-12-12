/* turbomost: the keys a terminal sends in a way of its own. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_KEY_LEARN_H
#define TURBOMOST_KEY_LEARN_H

/* Read the keys learned for this $TERM; they go over those the library knows. */
void key_learn_load (void);
/* The dialog that learns them. */
void key_learn_run (void);

#endif

/* turbomost: notifications of the desktop. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_NOTIFIER_H
#define TURBOMOST_NOTIFIER_H

#include "lib/global.h"

/* Called by the UI thread through a select channel, with the key of a notification clicked */
typedef void (*notifier_fn) (const char *key);

/* Show a notification. The body is in the markup of the desktop. Connects at the first one. */
void notifier_show (const char *key, const char *title, const char *body, gboolean silent,
                    notifier_fn clicked);
void notifier_done (void);
/* Bring the window of the terminal to the front, where it is known. */
void notifier_raise_window (void);

#endif

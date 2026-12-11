/* turbomost: notifications of the desktop. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_NOTIFIER_H
#define TURBOMOST_NOTIFIER_H

#include "lib/global.h"

/* Called by the UI thread through a select channel, with the key of a notification clicked or
   what was chosen at the icon of the panel, as in tray.h */
typedef void (*notifier_fn) (const char *key);

/* Connect to the desktop and put the icon in the panel. */
gboolean notifier_start (notifier_fn clicked);
/* Show a notification. The body is in the markup of the desktop. */
void notifier_show (const char *key, const char *title, const char *body, gboolean silent);
/* The messages not read: the icon in the panel tells of them, the one of the dock counts them */
void notifier_set_unread (gint64 count);
void notifier_done (void);
/* Bring the window of the terminal to the front, where it is known. */
void notifier_raise_window (void);

#endif

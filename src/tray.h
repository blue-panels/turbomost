/* turbomost: the icon in the panel. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_TRAY_H
#define TURBOMOST_TRAY_H

#include <gio/gio.h>

#define TRAY_OPEN "tray open"
#define TRAY_QUIT "tray quit"

/* All of these are for the thread of the notifier. The function is told TRAY_OPEN or TRAY_QUIT. */
void tray_start (GDBusConnection *bus, void (*push) (const char *key));
void tray_stop (void);
/* A GSourceFunc: whether there is something to read */
gboolean tray_set_unread (gpointer unread);

#endif

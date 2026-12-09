/* turbomost: the menu of the chat. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_CHAT_MENU_H
#define TURBOMOST_CHAT_MENU_H

#include "lib/global.h"
#include "lib/widget.h"

/* The menu sends its commands to the dialog. */
WMenuBar *chat_menu_add (WDialog *dialog);

#endif

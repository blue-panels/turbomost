/* turbomost: interactive Mattermost login. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_LOGIN_H
#define TURBOMOST_LOGIN_H

#include "lib/global.h"

/* Each asks for a server, offering this one, and signs in. The address, NULL if cancelled */
char *login_run (const char *offer);
char *login_password (const char *offer);
gboolean login_console (gboolean use_oauth, GError **error);

#endif

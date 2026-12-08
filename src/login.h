/* turbomost: interactive Mattermost login. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_LOGIN_H
#define TURBOMOST_LOGIN_H

#include "lib/global.h"

gboolean login_run (void);
gboolean login_password (void);
gboolean login_console (gboolean use_oauth, GError **error);

#endif

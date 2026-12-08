/* turbomost: Mattermost Desktop SSO. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_DESKTOP_LOGIN_H
#define TURBOMOST_DESKTOP_LOGIN_H

#include "net/http-request.h"

char *desktop_login (const char *host, GError **error);
char *desktop_callback_token (const char *host, const char *nonce, const char *uri);

#endif

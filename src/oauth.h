/* turbomost: browser-based Mattermost sign-in. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_OAUTH_H
#define TURBOMOST_OAUTH_H

#include "lib/global.h"

#define OAUTH_REDIRECT_PORT 8765
#define OAUTH_REDIRECT_URI  "http://127.0.0.1:" G_STRINGIFY (OAUTH_REDIRECT_PORT) "/callback"

char *oauth_login (const char *host, const char *client_id, GError **error);
char *oauth_random (GError **error);
char *oauth_challenge (const char *verifier);
char *oauth_callback_code (const char *request, const char *state, gboolean *denied);

#endif

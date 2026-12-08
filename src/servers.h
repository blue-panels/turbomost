/* turbomost: the servers signed in to. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_SERVERS_H
#define TURBOMOST_SERVERS_H

#include "lib/global.h"

/* The addresses of the servers, the main one first */
GPtrArray *servers_load (void);
gboolean servers_same (const char *host, const char *other);
/* The file with the token of a server */
char *servers_token_file (const char *host);
/* Keep the token of a server, which is added to the others if it is new. */
gboolean servers_sign_in (const char *host, const char *token, GError **error);
/* Forget a server and its token. The next one becomes the main one. */
gboolean servers_remove (const char *host, GError **error);

#endif

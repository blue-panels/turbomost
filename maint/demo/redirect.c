/* turbomost demo: send the connections to *.localhost:443 to the fake server.
 *
 * The fake server cannot listen on 443 without root. This library, preloaded into the program
 * that is recorded, changes the port of a connection to 127.0.0.1:443 into that of the fake
 * server, so that the program shows plain addresses such as https://chat.acme.localhost.
 * GPL-3.0-or-later, see COPYING. */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

int
connect (int fd, const struct sockaddr *address, socklen_t length)
{
    static int (*real) (int, const struct sockaddr *, socklen_t) = NULL;
    const char *port = getenv ("TURBOMOST_DEMO_PORT");

    if (real == NULL)
        real = (int (*) (int, const struct sockaddr *, socklen_t)) dlsym (RTLD_NEXT, "connect");

    if (port != NULL && address->sa_family == AF_INET && length >= sizeof (struct sockaddr_in))
    {
        struct sockaddr_in to;

        memcpy (&to, address, sizeof (to));
        if (to.sin_addr.s_addr == htonl (INADDR_LOOPBACK) && to.sin_port == htons (443))
        {
            to.sin_port = htons ((unsigned short) atoi (port));
            return real (fd, (const struct sockaddr *) &to, sizeof (to));
        }
    }
    /* The fake server has no IPv6: the program goes on to IPv4 at once. */
    if (port != NULL && address->sa_family == AF_INET6)
    {
        const struct sockaddr_in6 *to = (const struct sockaddr_in6 *) address;

        if (IN6_IS_ADDR_LOOPBACK (&to->sin6_addr) && to->sin6_port == htons (443))
        {
            errno = ECONNREFUSED;
            return -1;
        }
    }
    return real (fd, address, length);
}

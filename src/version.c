/* turbomost: what --version and --help print. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <json-glib/json-glib.h>
#ifdef HAVE_LUA_MARKDOWN
#include <lua.h>
#endif

#include "lib/global.h"
#include "lib/tty/tty.h"

#include "src/net/http-curl.h"
#include "version.h"

/* --------------------------------------------------------------------------------------------- */

void
version_usage (FILE *out)
{
    fputs ("Usage: turbomost [OPTION]\n"
           "       turbomost ctl COMMAND ...\n"
           "A Mattermost client for the terminal.\n"
           "\n"
           "  --login-token       sign in with the MMAUTHTOKEN cookie of a session in the browser\n"
           "  --login-password    sign in with a user name and a password\n"
           "  --login             sign in through GitLab in the browser\n"
           "  --login-oauth       sign in through OAuth, with oauth_client_id of the settings\n"
           "  --send-scheduled    send the messages kept here whose time has come, and exit\n"
           "  --version           print the version and the libraries, and exit\n"
           "  --help              print this help, and exit\n"
           "  ctl COMMAND ...     read, prepare and schedule messages without a screen;\n"
           "                      turbomost ctl help lists the commands\n"
           "\n"
           "With no option it runs full screen: F1 lists the keys, F2 opens the menu.\n"
           "See turbomost(1).\n",
           out);
}

/* --------------------------------------------------------------------------------------------- */

void
version_print (void)
{
    char *error = NULL;
    const http_curl_version_t *curl;
    char *chafa = g_find_program_in_path ("chafa");
    // chafa is run through timeout.
    char *timeout = g_find_program_in_path ("timeout");

    printf ("turbomost %s\n", mc_global.mc_version);
    puts ("   a Mattermost client on the widgets of bluerig.");
    printf ("Built with GLib %d.%d.%d (using GLib %u.%u.%u)\n", GLIB_MAJOR_VERSION, GLIB_MINOR_VERSION,
            GLIB_MICRO_VERSION, glib_major_version, glib_minor_version, glib_micro_version);
    printf ("Built with json-glib %s\n", JSON_VERSION_S);
#ifdef HAVE_SLANG
    printf ("Built with S-Lang %s (using S-Lang %s)\n", SLANG_VERSION_STRING, SLang_Version_String);
#else
    printf ("Built with %s (using %s)\n", NCURSES_LIB_DISPLAYNAME, curses_version ());
#endif
    // libcurl is loaded now, as it is when the program runs.
    (void) http_curl_load (&error);
    curl = http_curl_version ();
    if (curl != NULL)
        printf ("Using libcurl %s, %s\n", curl->version, curl->ssl_version != NULL ? curl->ssl_version : "no TLS");
    else
        printf ("Without libcurl: %s\n", error != NULL ? error : "not found");
    g_free (error);
#ifdef HAVE_LUA_MARKDOWN
    printf ("With Markdown drawn by lua-markdown on %s\n", LUA_RELEASE);
#else
    puts ("With Markdown drawn by its own code, without Lua");
#endif
#ifdef HAVE_LIBGPM
    puts ("With mouse support in xterm and the Linux console");
#else
    puts ("With mouse support in xterm");
#endif
#ifdef HAVE_TEXTMODE_X11_SUPPORT
    puts ("With X11 events");
#endif
#ifdef ENABLE_NLS
    puts ("With translations");
#endif
    printf ("Pictures: kitty graphics; sixel %s\n",
            chafa == NULL ? "needs chafa, not found" : timeout == NULL ? "needs timeout, not found" : "through chafa");
    g_free (chafa);
    g_free (timeout);
}

/*
   The http plugin: libcurl, loaded at run time.

   Copyright (C) 2026
   Ilia Maslakov <il.smind@gmail.com>

   Written by:
   Ilia Maslakov <il.smind@gmail.com>, 2026

   This file is part of bluerig.

   bluerig is free software: you can redistribute it
   and/or modify it under the terms of the GNU General Public License as
   published by the Free Software Foundation, either version 3 of the License,
   or (at your option) any later version.

   bluerig is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/** \file http-curl.c
 *  \brief Source: libcurl loaded at run time, as libpq is by the query plugin
 */

#include <config.h>

#include <gmodule.h>

#include "lib/global.h"

#include "http-curl.h"

/*** global variables ****************************************************************************/

/*** file scope macro definitions ****************************************************************/

#define HTTP_CURL_FUNCTION(f) g_module_symbol (http_curl_module, #f, (void *) &http_curl.f)

/*** file scope type declarations ****************************************************************/

/*** forward declarations (file scope functions) *************************************************/

/*** file scope variables ************************************************************************/

/* The files of the library: that of OpenSSL, then that of GnuTLS (Debian), then the development
   link */
static const char *const http_curl_sonames[] = {
    "libcurl.so.4",
    "libcurl-gnutls.so.4",
    "libcurl",
};

static GModule *http_curl_module = NULL;
static gboolean http_curl_probed = FALSE;
static char *http_curl_error = NULL;
static http_curl_t http_curl;
static const http_curl_version_t *http_curl_info = NULL;

/* --------------------------------------------------------------------------------------------- */
/*** file scope functions ************************************************************************/
/* --------------------------------------------------------------------------------------------- */

static gboolean
http_curl_symbols (void)
{
    return HTTP_CURL_FUNCTION (curl_global_init) && HTTP_CURL_FUNCTION (curl_version_info)
        && HTTP_CURL_FUNCTION (curl_getdate)
        && HTTP_CURL_FUNCTION (curl_easy_strerror) && HTTP_CURL_FUNCTION (curl_easy_init)
        && HTTP_CURL_FUNCTION (curl_easy_setopt) && HTTP_CURL_FUNCTION (curl_easy_getinfo)
        && HTTP_CURL_FUNCTION (curl_easy_perform)
        && HTTP_CURL_FUNCTION (curl_easy_cleanup) && HTTP_CURL_FUNCTION (curl_slist_append)
        && HTTP_CURL_FUNCTION (curl_slist_free_all) && HTTP_CURL_FUNCTION (curl_multi_init)
        && HTTP_CURL_FUNCTION (curl_multi_setopt) && HTTP_CURL_FUNCTION (curl_multi_add_handle)
        && HTTP_CURL_FUNCTION (curl_multi_remove_handle) && HTTP_CURL_FUNCTION (curl_multi_perform)
        && HTTP_CURL_FUNCTION (curl_multi_poll) && HTTP_CURL_FUNCTION (curl_multi_wakeup)
        && HTTP_CURL_FUNCTION (curl_multi_info_read) && HTTP_CURL_FUNCTION (curl_multi_cleanup)
        && HTTP_CURL_FUNCTION (curl_url) && HTTP_CURL_FUNCTION (curl_url_cleanup)
        && HTTP_CURL_FUNCTION (curl_url_set) && HTTP_CURL_FUNCTION (curl_url_get)
        && HTTP_CURL_FUNCTION (curl_free) && HTTP_CURL_FUNCTION (curl_share_init)
        && HTTP_CURL_FUNCTION (curl_share_setopt) && HTTP_CURL_FUNCTION (curl_share_cleanup);
}

/* --------------------------------------------------------------------------------------------- */

static void
http_curl_probe (void)
{
    size_t i;

    for (i = 0; i < G_N_ELEMENTS (http_curl_sonames) && http_curl_module == NULL; i++)
        http_curl_module = g_module_open (http_curl_sonames[i], G_MODULE_BIND_LAZY);
    if (http_curl_module == NULL)
    {
        http_curl_error = g_strdup (_ ("libcurl.so.4 is not found: libcurl4 should be installed"));
        return;
    }

    // curl_multi_wakeup () is the newest function: an older libcurl lacks it
    if (!http_curl_symbols ())
        http_curl_error = g_strdup_printf (_ ("%s is older than libcurl 7.68.0: %s"),
                                           g_module_name (http_curl_module), g_module_error ());
    else
    {
        const http_curl_version_t *info = http_curl.curl_version_info (HTTP_CURLVERSION_SIXTH);

        if (info == NULL || info->version_num < HTTP_CURL_MIN_VERSION)
            http_curl_error = g_strdup (_ ("libcurl is older than 7.68.0"));
        // a lookup of a name that blocks would hold a cancel and the end of the editor
        else if ((info->features & HTTP_CURL_VERSION_ASYNCHDNS) == 0)
            http_curl_error = g_strdup_printf (
                _ ("libcurl %s looks names up without a thread of its own"), info->version);
        else if (http_curl.curl_global_init (HTTP_CURL_GLOBAL_DEFAULT) != HTTP_CURLE_OK)
            http_curl_error = g_strdup (_ ("libcurl cannot be initialized"));
        else
        {
            (void) HTTP_CURL_FUNCTION (curl_ws_recv);
            (void) HTTP_CURL_FUNCTION (curl_ws_send);
            http_curl_info = info;
        }
    }

    if (http_curl_error != NULL)
    {
        g_module_close (http_curl_module);
        http_curl_module = NULL;
    }
}

/* --------------------------------------------------------------------------------------------- */
/*** public functions ****************************************************************************/
/* --------------------------------------------------------------------------------------------- */

const http_curl_t *
http_curl_load (char **error)
{
    if (!http_curl_probed)
    {
        http_curl_probed = TRUE;
        http_curl_probe ();
    }
    if (http_curl_module == NULL)
    {
        if (error != NULL)
            *error = g_strdup (http_curl_error);
        return NULL;
    }
    return &http_curl;
}

/* --------------------------------------------------------------------------------------------- */

const http_curl_version_t *
http_curl_version (void)
{
    return http_curl_info;
}

/* --------------------------------------------------------------------------------------------- */

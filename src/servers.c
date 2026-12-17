/* turbomost: the servers signed in to. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <string.h>

#include <glib/gstdio.h>

#include "lib/global.h"
#include "lib/mcconfig.h"

#include "net/http-file.h"
#include "servers.h"

/* The main server has the keys of the time when it was the only one: "host" in the settings and
   the file "token". The others are in "servers", each with a file of its own. */

/* --------------------------------------------------------------------------------------------- */

/* As it is compared: in small letters, with no "/" at its end; "https://" may be left out. */
static char *
servers_normal (const char *host)
{
    g_autofree char *full = g_ascii_strncasecmp (host, "https://", 8) == 0 || strstr (host, "://") != NULL
        ? g_strdup (host) : g_strconcat ("https://", host, (char *) NULL);
    char *normal = g_ascii_strdown (full, -1);
    gsize len = strlen (normal);

    while (len > 0 && normal[len - 1] == '/')
        normal[--len] = '\0';
    return normal;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
servers_same (const char *host, const char *other)
{
    g_autofree char *a = servers_normal (host);
    g_autofree char *b = servers_normal (other);

    return strcmp (a, b) == 0;
}

/* --------------------------------------------------------------------------------------------- */

static gint
servers_find (const GPtrArray *servers, const char *host)
{
    for (guint i = 0; i < servers->len; i++)
        if (servers_same (g_ptr_array_index ((GPtrArray *) servers, i), host))
            return (gint) i;
    return -1;
}

/* --------------------------------------------------------------------------------------------- */

GPtrArray *
servers_load (void)
{
    GPtrArray *servers = g_ptr_array_new_with_free_func (g_free);
    g_autofree char *host =
        mc_config_get_string (mc_global.main_config, CONFIG_APP_SECTION, "host", "");
    g_auto (GStrv) others =
        mc_config_get_string_list (mc_global.main_config, CONFIG_APP_SECTION, "servers", NULL);

    if (*host != '\0')
        g_ptr_array_add (servers, g_steal_pointer (&host));
    // Without a main server there is no token to connect with.
    for (char **other = others; servers->len != 0 && other != NULL && *other != NULL; other++)
        if (**other != '\0' && servers_find (servers, *other) < 0)
            g_ptr_array_add (servers, g_strdup (*other));
    return servers;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
servers_save (const GPtrArray *servers, GError **error)
{
    const char *host = g_ptr_array_index ((GPtrArray *) servers, 0);

    mc_config_set_string (mc_global.main_config, CONFIG_APP_SECTION, "host", host);
    if (servers->len > 1)
        mc_config_set_string_list (mc_global.main_config, CONFIG_APP_SECTION, "servers",
                                   (const char *const *) servers->pdata + 1, servers->len - 1);
    else
        (void) mc_config_del_key (mc_global.main_config, CONFIG_APP_SECTION, "servers");
    return mc_config_save_file (mc_global.main_config, error);
}

/* --------------------------------------------------------------------------------------------- */

/* servers_save () that leaves the settings as they were if it cannot save them */
static gboolean
servers_change (const GPtrArray *servers, const GPtrArray *before, GError **error)
{
    if (servers_save (servers, error))
        return TRUE;
    if (before->len != 0)
        (void) servers_save (before, NULL);
    else
        mc_config_set_string (mc_global.main_config, CONFIG_APP_SECTION, "host", "");
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

static char *
servers_main_token_file (void)
{
    return g_build_filename (mc_config_get_path (), "token", (char *) NULL);
}

/* --------------------------------------------------------------------------------------------- */

static char *
servers_other_token_file (const char *host)
{
    g_autofree char *normal = servers_normal (host);
    const char *name = g_str_has_prefix (normal, "https://") ? normal + strlen ("https://") : normal;
    g_autofree char *part = g_uri_escape_string (name, NULL, FALSE);
    g_autofree char *file = g_strconcat ("token-", part, (char *) NULL);

    return g_build_filename (mc_config_get_path (), file, (char *) NULL);
}

/* --------------------------------------------------------------------------------------------- */

char *
servers_token_file (const char *host)
{
    g_autoptr (GPtrArray) servers = servers_load ();

    return servers_find (servers, host) == 0 ? servers_main_token_file ()
                                             : servers_other_token_file (host);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
servers_sign_in (const char *host, const char *token, GError **error)
{
    g_autoptr (GPtrArray) before = servers_load ();
    g_autofree char *path = NULL;

    if (servers_find (before, host) < 0)
    {
        g_autoptr (GPtrArray) servers = servers_load ();

        g_ptr_array_add (servers, g_strdup (host));
        // Do not leave a credential for one server configured against another.
        path = before->len == 0 ? servers_main_token_file () : servers_other_token_file (host);
        if (!http_file_write_private (path, "", 0, error) || !servers_change (servers, before, error))
            return FALSE;
    }
    else
        path = servers_token_file (host);

    return http_file_write_private (path, token, strlen (token), error);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
servers_remove (const char *host, GError **error)
{
    g_autoptr (GPtrArray) before = servers_load ();
    g_autoptr (GPtrArray) servers = servers_load ();
    const gint index = servers_find (before, host);
    g_autofree char *main_file = servers_main_token_file ();
    g_autofree char *file = NULL;
    g_autoptr (GBytes) token = NULL;
    gsize len = 0;
    const char *data;

    if (index < 0 || before->len < 2)
    {
        g_set_error_literal (error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "There is no other server.");
        return FALSE;
    }

    g_ptr_array_remove_index (servers, (guint) index);
    if (index > 0)
    {
        file = servers_other_token_file (host);
        if (!servers_change (servers, before, error))
            return FALSE;
        (void) g_unlink (file);
        return TRUE;
    }

    // The next server takes the place, and its token that of the token removed. The tokens are
    // never configured against each other's server.
    file = servers_other_token_file (g_ptr_array_index (servers, 0));
    token = http_file_read_private (file, NULL);
    if (!http_file_write_private (main_file, "", 0, error)
        || !servers_change (servers, before, error))
        return FALSE;
    data = token != NULL ? g_bytes_get_data (token, &len) : NULL;
    if (data != NULL && !http_file_write_private (main_file, data, len, error))
        return FALSE;
    (void) g_unlink (file);
    return TRUE;
}

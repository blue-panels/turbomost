/* turbomost: clipboard event handlers.  GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <string.h>

#include "lib/global.h"
#include "lib/event.h"
#include "lib/fileloc.h"
#include "lib/mcconfig.h"

#include "clipboard.h"

/* --------------------------------------------------------------------------------------------- */

static gboolean
clipboard_save (const gchar *group, const gchar *name, gpointer init_data, gpointer data)
{
    char *path = mc_config_get_full_path (EDIT_HOME_CLIP_FILE);

    (void) group;
    (void) name;
    (void) init_data;

    if (data != NULL)
        (void) g_file_set_contents (path, data, -1, NULL);
    g_free (path);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
clipboard_load (const gchar *group, const gchar *name, gpointer init_data, gpointer data)
{
    ev_clipboard_text_from_file_t *event = data;
    char *path = mc_config_get_full_path (EDIT_HOME_CLIP_FILE);

    (void) group;
    (void) name;
    (void) init_data;

    event->len = 0;
    event->ret = g_file_get_contents (path, event->text, &event->len, NULL) && event->len != 0;
    g_free (path);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
clipboard_external (const gchar *group, const gchar *name, gpointer init_data, gpointer data)
{
    const char *setting = init_data;
    const gboolean store = strcmp (setting, "clipboard_store") == 0;
    char *command = mc_config_get_string (mc_global.main_config, CONFIG_MISC_SECTION, setting, "");
    char **argv = NULL;
    int argc;

    (void) group;
    (void) name;
    (void) data;

    if (g_shell_parse_argv (command, &argc, &argv, NULL))
    {
        char *path = mc_config_get_full_path (EDIT_HOME_CLIP_FILE);

        if (store)
        {
            argv = g_renew (char *, argv, argc + 2);
            argv[argc] = g_strdup (path);
            argv[argc + 1] = NULL;
            (void) g_spawn_sync (NULL, argv, NULL,
                                 G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL
                                     | G_SPAWN_STDERR_TO_DEV_NULL,
                                 NULL, NULL, NULL, NULL, NULL, NULL);
        }
        else
        {
            char *text = NULL;
            int status;

            if (g_spawn_sync (NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL,
                              NULL, NULL, &text, NULL, &status, NULL)
                && status == 0)
                (void) g_file_set_contents (path, text, -1, NULL);
            g_free (text);
        }

        g_free (path);
    }

    g_strfreev (argv);
    g_free (command);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
clipboard_init (GError **error)
{
    static char store[] = "clipboard_store";
    static char paste[] = "clipboard_paste";
    static const event_init_t events[] = {
        { MCEVENT_GROUP_CORE, "clipboard_file_to_ext_clip", clipboard_external, store },
        { MCEVENT_GROUP_CORE, "clipboard_file_from_ext_clip", clipboard_external, paste },
        { MCEVENT_GROUP_CORE, "clipboard_text_to_file", clipboard_save, NULL },
        { MCEVENT_GROUP_CORE, "clipboard_text_from_file", clipboard_load, NULL },
        { NULL, NULL, NULL, NULL },
    };

    return mc_event_mass_add (events, error);
}

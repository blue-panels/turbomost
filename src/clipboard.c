/* turbomost: clipboard event handlers.  GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "lib/global.h"
#include "lib/event.h"
#include "lib/fileloc.h"
#include "lib/mcconfig.h"
#include "lib/tty/tty.h"

#include "clipboard.h"

/* The longest base64 text xterm takes; a longer one is not sent at all */
#define CLIPBOARD_OSC52_MAX 100000

/* --------------------------------------------------------------------------------------------- */

/* Write into the file and not over it: programs may share it by a symlink. */
static void
clipboard_write (const char *text, gsize len)
{
    g_autofree char *path = mc_config_get_full_path (EDIT_HOME_CLIP_FILE);
    g_autofree char *dir = g_path_get_dirname (path);
    int fd;

    (void) g_mkdir_with_parents (dir, 0700);
    fd = open (path, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, S_IRUSR | S_IWUSR);
    while (fd >= 0 && len != 0)
    {
        const ssize_t n = write (fd, text, len);

        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        text += n;
        len -= (gsize) n;
    }
    if (fd >= 0)
        (void) close (fd);
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
clipboard_save (const gchar *group, const gchar *name, gpointer init_data, gpointer data)
{
    (void) group;
    (void) name;
    (void) init_data;

    if (data != NULL)
        clipboard_write (data, strlen (data));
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

/* Put the text of the file on the clipboard of the terminal, with the OSC 52 sequence. */
static void
clipboard_osc52 (const char *path)
{
    g_autofree char *text = NULL;
    g_autofree char *base64 = NULL;
    g_autofree char *sequence = NULL;
    gsize len;

    // The Linux console does not know the sequence and may show it as text.
    if (!mc_global.tty.xterm_flag || !g_file_get_contents (path, &text, &len, NULL)
        || (len + 2) / 3 * 4 > CLIPBOARD_OSC52_MAX)
        return;

    base64 = g_base64_encode ((const guchar *) text, len);
    sequence = g_strconcat ("\033]52;c;", base64, "\033\\", (char *) NULL);
    tty_refresh ();
    tty_raw_write (sequence, strlen (sequence));
}

/* --------------------------------------------------------------------------------------------- */

/* Run a command of the settings in a shell, as mc does. */
static gboolean
clipboard_run (const char *command, char **output)
{
    char shell[] = "/bin/sh", option[] = "-c";
    g_autofree char *line = g_strdup (command);
    char *argv[] = { shell, option, line, NULL };
    int status;

    return g_spawn_sync (NULL, argv, NULL,
                         G_SPAWN_STDERR_TO_DEV_NULL | (output == NULL ? G_SPAWN_STDOUT_TO_DEV_NULL : 0),
                         NULL, NULL, output, NULL, &status, NULL)
        && status == 0;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
clipboard_store (const gchar *group, const gchar *name, gpointer init_data, gpointer data)
{
    g_autofree char *command =
        mc_config_get_string (mc_global.main_config, CONFIG_MISC_SECTION, "clipboard_store", "");
    g_autofree char *path = mc_config_get_full_path (EDIT_HOME_CLIP_FILE);

    (void) group;
    (void) name;
    (void) init_data;
    (void) data;

    if (mc_config_get_bool (mc_global.main_config, CONFIG_MISC_SECTION, "clipboard_osc52", TRUE))
        clipboard_osc52 (path);
    if (*command != '\0')
    {
        g_autofree char *quoted = g_shell_quote (path);
        g_autofree char *line = g_strconcat (command, " ", quoted, (char *) NULL);

        (void) clipboard_run (line, NULL);
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
clipboard_paste (const gchar *group, const gchar *name, gpointer init_data, gpointer data)
{
    g_autofree char *command =
        mc_config_get_string (mc_global.main_config, CONFIG_MISC_SECTION, "clipboard_paste", "");
    g_autofree char *text = NULL;

    (void) group;
    (void) name;
    (void) init_data;
    (void) data;

    // An empty clipboard leaves what was copied here.
    if (*command != '\0' && clipboard_run (command, &text) && *text != '\0')
        clipboard_write (text, strlen (text));
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

gboolean
clipboard_init (GError **error)
{
    static const event_init_t events[] = {
        { MCEVENT_GROUP_CORE, "clipboard_file_to_ext_clip", clipboard_store, NULL },
        { MCEVENT_GROUP_CORE, "clipboard_file_from_ext_clip", clipboard_paste, NULL },
        { MCEVENT_GROUP_CORE, "clipboard_text_to_file", clipboard_save, NULL },
        { MCEVENT_GROUP_CORE, "clipboard_text_from_file", clipboard_load, NULL },
        { NULL, NULL, NULL, NULL },
    };

    return mc_event_mass_add (events, error);
}

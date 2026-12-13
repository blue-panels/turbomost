/* turbomost: a viewer of files run in the terminal of the program. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <gio/gio.h>
#include <stdio.h>
#include <string.h>

#include "lib/global.h"
#include "lib/mcconfig.h"
#include "lib/tty/key.h"
#include "lib/tty/mouse.h"
#include "lib/tty/tty.h"
#include "lib/util.h"
#include "lib/widget.h"

#include "external-viewer.h"

/* --------------------------------------------------------------------------------------------- */

static char *
external_viewer_mime (const char *path)
{
    g_autofree char *name = g_path_get_basename (path);
    g_autofree char *type = g_content_type_guess (name, NULL, 0, NULL);

    return g_content_type_get_mime_type (type);
}

/* --------------------------------------------------------------------------------------------- */

/* An archive that mcommander goes into, as its plugin arcmc has them in misc/magic.ini */
static gboolean
external_viewer_archive (const char *path)
{
    static const char *const ends[] = { ".tar", ".tar.gz", ".tgz", ".tar.bz2", ".tbz2", ".tar.xz",
                                        ".txz", ".tar.zst", ".tzst", ".zip", ".jar", ".war", ".ear",
                                        ".7z", ".cpio", ".rpm", ".spm", NULL };
    g_autofree char *lower = g_ascii_strdown (path, -1);

    for (const char *const *end = ends; *end != NULL; end++)
        if (g_str_has_suffix (lower, *end))
            return TRUE;
    return FALSE;
}

/* --------------------------------------------------------------------------------------------- */

/* Whether this mcommander has --browse, one panel in an archive, read only, that Esc leaves. Asked
   once: the program does not change while this one runs. */
static gboolean
external_viewer_browses (const char *mcommander)
{
    static char *asked = NULL;
    static gboolean browses = FALSE;
    const char *argv[] = { mcommander, "--help", NULL };
    g_autofree char *out = NULL;

    if (g_strcmp0 (asked, mcommander) == 0)
        return browses;
    g_free (asked);
    asked = g_strdup (mcommander);
    browses = g_spawn_sync (NULL, (char **) argv, NULL, G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &out,
                            NULL, NULL, NULL)
        && out != NULL && strstr (out, "--browse") != NULL;
    return browses;
}

/* --------------------------------------------------------------------------------------------- */

/* The command, the file after it; NULL for none. The settings may name one, as "mcommander -v";
   mcommander views all it can, less only text. */
static char **
external_viewer_argv (const char *path)
{
    g_autofree char *setting =
        mc_config_get_string (mc_global.main_config, CONFIG_APP_SECTION, "viewer", "");
    g_autofree char *mime = external_viewer_mime (path);
    const gboolean text = mime != NULL && g_str_has_prefix (mime, "text/");
    const char *const mcommander[] = { "mcommander", "-v", NULL };
    // -+F: it stays when LESS says to quit on a short file, which would take the screen back at once;
    // -L: no LESSOPEN, which would run a program of its own on the file of another person.
    const char *const less[] = { "less", "-+F", "-L", NULL };
    g_auto (GStrv) words = NULL;
    g_autofree char *program = NULL;
    gboolean ours = FALSE;  // mcommander chosen here, not named in the settings
    GPtrArray *argv;

    // The first that is there: one named but not installed gives way to the next.
    if (*g_strstrip (setting) == '\0' || !g_shell_parse_argv (setting, NULL, &words, NULL)
        || (program = g_find_program_in_path (words[0])) == NULL)
    {
        g_clear_pointer (&words, g_strfreev);
        words = g_strdupv ((char **) mcommander);
        program = g_find_program_in_path (words[0]);
        ours = program != NULL;
    }
    if (program == NULL && text)
    {
        g_clear_pointer (&words, g_strfreev);
        words = g_strdupv ((char **) less);
        program = g_find_program_in_path (words[0]);
    }
    if (program == NULL)
        return NULL;

    argv = g_ptr_array_new ();
    // mcommander goes into an archive in its panel, as Enter on it there, and views the rest. One
    // with --browse has the archive alone, and Esc leaves it; an older one has its whole screen.
    if (ours && external_viewer_archive (path))
    {
        const gboolean browses = external_viewer_browses (program);

        g_ptr_array_add (argv, g_steal_pointer (&program));
        g_ptr_array_add (argv, browses ? g_strconcat ("--browse=", path, (char *) NULL)
                                       : g_strconcat ("Arcmc:", path, (char *) NULL));
        g_ptr_array_add (argv, NULL);
        return (char **) g_ptr_array_free (argv, FALSE);
    }
    g_ptr_array_add (argv, g_steal_pointer (&program));
    for (char **word = words + 1; *word != NULL; word++)
        g_ptr_array_add (argv, g_strdup (*word));
    g_ptr_array_add (argv, g_strdup (path));
    g_ptr_array_add (argv, NULL);
    return (char **) g_ptr_array_free (argv, FALSE);
}

/* --------------------------------------------------------------------------------------------- */
/*** public functions ****************************************************************************/
/* --------------------------------------------------------------------------------------------- */

gboolean
external_viewer_takes (const char *path)
{
    g_autofree char *mime = external_viewer_mime (path);
    g_auto (GStrv) argv = NULL;

    if (mime != NULL
        && (g_str_has_prefix (mime, "image/") || g_str_has_prefix (mime, "video/")
            || g_str_has_prefix (mime, "audio/")))
        return FALSE;
    argv = external_viewer_argv (path);
    return argv != NULL;
}

/* --------------------------------------------------------------------------------------------- */

/* As mcommander runs a program: the terminal given back as the shell has it, and taken again. */
gboolean
external_viewer_run (const char *path)
{
    g_auto (GStrv) argv = external_viewer_argv (path);
    int status;

    if (argv == NULL)
        return FALSE;

    channels_down ();
    disable_mouse ();
    disable_bracketed_paste ();
    disable_kitty_keyboard ();
    tty_reset_shell_mode ();
    tty_keypad (FALSE);
    tty_reset_screen ();
    numeric_keypad_mode ();
    tty_exit_ca_mode ();

    status = my_systemv (argv[0], argv);

    tty_enter_ca_mode ();
    tty_reset_prog_mode ();
    tty_flush_input ();
    tty_keypad (TRUE);
    tty_raw_mode ();
    channels_up ();
    enable_mouse ();
    enable_bracketed_paste ();
    enable_kitty_keyboard ();
    if (mc_global.tty.alternate_plus_minus)
        application_keypad_mode ();
    repaint_screen ();
    return status == 0;
}

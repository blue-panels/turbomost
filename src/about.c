/* turbomost: what this program is. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "lib/global.h"
#include "lib/strutil.h"
#include "lib/widget.h"

#include "about.h"

#define PICTURE_FILE "about.txt"

/* --------------------------------------------------------------------------------------------- */

/* A label centers each of its lines: equal ones keep the picture. */
static char *
about_equal_lines (const char *text)
{
    g_auto (GStrv) lines = g_strsplit (text, "\n", -1);
    int width = 0;

    for (char **line = lines; *line != NULL; line++)
        width = MAX (width, str_term_width1 (*line));
    for (char **line = lines; *line != NULL; line++)
    {
        char *equal = g_strdup (str_fit_to_term (*line, width, J_LEFT));

        g_free (*line);
        *line = equal;
    }
    return g_strjoinv ("\n", lines);
}

/* --------------------------------------------------------------------------------------------- */

/* The picture of the data files, nothing if it is not there */
static char *
about_picture (void)
{
    const char *const dirs[] = { mc_global.sysconfig_dir, mc_global.share_data_dir };

    for (guint i = 0; i < G_N_ELEMENTS (dirs); i++)
    {
        g_autofree char *path = g_build_filename (dirs[i], PICTURE_FILE, (char *) NULL);
        g_autofree char *picture = NULL;

        if (g_file_get_contents (path, &picture, NULL, NULL) && g_utf8_validate (picture, -1, NULL))
            return about_equal_lines (g_strchomp (picture));
    }
    return g_strdup ("");
}

/* --------------------------------------------------------------------------------------------- */

void
about_box (void)
{
    g_autofree char *version = g_strdup_printf ("%s %s", PACKAGE_NAME, mc_global.mc_version);
    g_autofree char *picture = about_picture ();

    quick_widget_t quick_widgets[] = {
        QUICK_LABEL (version, NULL),
        QUICK_LABEL (_ ("A Mattermost client on the widgets of bluerig."), NULL),
        QUICK_LABEL (picture, NULL),
        QUICK_SEPARATOR (FALSE),
        QUICK_LABEL ("GPL-3.0-or-later", NULL),
        QUICK_START_BUTTONS (TRUE, TRUE),
        QUICK_BUTTON (_ ("&OK"), B_ENTER, NULL, NULL),
        QUICK_END,
    };

    WRect r = { -1, -1, 0, 40 };

    quick_dialog_t qdlg = {
        .rect = r,
        .title = _ ("About"),
        .help = NULL,
        .widgets = quick_widgets,
        .callback = NULL,
        .mouse_callback = NULL,
    };

    for (guint i = 0; i < G_N_ELEMENTS (quick_widgets); i++)
        if (quick_widgets[i].widget_type == quick_label)
            quick_widgets[i].pos_flags = WPOS_KEEP_TOP | WPOS_CENTER_HORZ;

    (void) quick_dialog (&qdlg);
}

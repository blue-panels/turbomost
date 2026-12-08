/* turbomost: a picture in a window of the terminal. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <gio/gio.h>
#include <string.h>

#include "lib/global.h"
#include "lib/strutil.h"
#include "lib/tty/key.h"
#include "lib/tty/sixel.h"
#include "lib/tty/tty.h"
#include "lib/widget.h"

#include "picture-window.h"

enum
{
    PICTURE_PROBE = 6,       // cells of the picture that tells the size of a cell of chafa
    PICTURE_MIN_COLS = 30,   // for the title and the footer
    PICTURE_RESIZED = B_USER,
};

static struct
{
    mc_picture_t *picture;
    int cols, lines;  // of the picture
} window;

/* --------------------------------------------------------------------------------------------- */

/* The picture as a whole sixel sequence, at most so many cells of chafa large */
static char *
picture_sixel (const char *path, int cols, int lines, gboolean stretch, gsize *len)
{
    // A view keeps a small picture as it is, a size makes it as large.
    g_autofree char *size = g_strdup_printf (stretch ? "--size=%dx%d" : "--view-size=%dx%d", cols, lines);
    const char *argv[] = { "timeout", "15", "chafa", "--format=sixel", "--animate=off", "--probe=off",
                           "--margin-bottom=0", size, "--scale=1", "--", path, NULL, NULL };
    g_autoptr (GSubprocess) process = NULL;
    g_autoptr (GBytes) output = NULL;
    const char *data, *start, *end;
    gsize size_all;

    if (stretch)
    {
        argv[8] = "--scale=max";
        argv[9] = "--stretch";
        argv[10] = "--";
        argv[11] = path;
    }
    process = g_subprocess_newv (argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
                                 NULL);
    if (process == NULL || !g_subprocess_communicate (process, NULL, NULL, &output, NULL, NULL)
        || !g_subprocess_get_successful (process))
        return NULL;

    // chafa hides the cursor before the picture and shows it after.
    data = g_bytes_get_data (output, &size_all);
    start = data != NULL ? g_strstr_len (data, (gssize) size_all, ESC_STR "P") : NULL;
    end = start != NULL
        ? g_strstr_len (start, (gssize) (size_all - (gsize) (start - data)), ESC_STR "\\") : NULL;
    if (end == NULL)
        return NULL;
    *len = (gsize) (end - start) + 2;
    return g_strndup (start, *len);
}

/* --------------------------------------------------------------------------------------------- */

static void
picture_measure (const char *sixel, gsize len, int *width, int *height)
{
    const char *data = memchr (sixel, 'q', len);

    *width = *height = 0;
    if (data != NULL)
        mc_sixel_measure (data + 1, len - (gsize) (data + 1 - sixel), width, height);
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
picture_load (const char *path)
{
    const int max_cols = COLS - 6, max_lines = LINES - 6;
    g_autofree char *probe = NULL;
    g_autofree char *sixel = NULL;
    int cell_width, cell_height, width, height;
    gsize len;

    tty_cell_size (&cell_width, &cell_height);
    if (!tty_draws_pictures () || cell_width <= 0 || cell_height <= 0 || max_cols < PICTURE_MIN_COLS
        || max_lines < 4)
        return FALSE;

    // chafa takes the size in cells, and its cells are not those of the terminal.
    probe = picture_sixel (path, PICTURE_PROBE, PICTURE_PROBE, TRUE, &len);
    if (probe == NULL)
        return FALSE;
    picture_measure (probe, len, &width, &height);
    if (width < PICTURE_PROBE || height < PICTURE_PROBE)
        return FALSE;

    sixel = picture_sixel (path, MAX (1, max_cols * cell_width * PICTURE_PROBE / width),
                           MAX (1, max_lines * cell_height * PICTURE_PROBE / height), FALSE, &len);
    if (sixel == NULL)
        return FALSE;
    picture_measure (sixel, len, &width, &height);
    window.cols = (width + cell_width - 1) / cell_width;
    window.lines = (height + cell_height - 1) / cell_height;
    if (width <= 0 || height <= 0 || window.cols > max_cols || window.lines > max_lines)
        return FALSE;

    window.picture = mc_picture_new_sixel (sixel, len, width, height);
    return window.picture != NULL;
}

/* --------------------------------------------------------------------------------------------- */

static void
picture_close (Widget *w, int result)
{
    DIALOG (w)->ret_value = result;
    dlg_close (DIALOG (w));
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
picture_callback (Widget *w, Widget *sender, widget_msg_t msg, int parm, void *data)
{
    switch (msg)
    {
    case MSG_DRAW:
    {
        const WRect cells = { w->rect.y + 1, w->rect.x + (w->rect.cols - window.cols) / 2,
                              window.lines, window.cols };
        const cb_ret_t result = dlg_default_callback (w, sender, msg, parm, data);

        widget_picture_set (w, 0, window.picture, &cells);
        return result;
    }

    case MSG_KEY:
        picture_close (w, parm == '\n' ? B_ENTER : B_CANCEL);
        return MSG_HANDLED;

    case MSG_RESIZE:
        // The picture has to be made again.
        picture_close (w, PICTURE_RESIZED);
        return MSG_HANDLED;

    default:
        return dlg_default_callback (w, sender, msg, parm, data);
    }
}

/* --------------------------------------------------------------------------------------------- */

static void
picture_mouse (Widget *w, mouse_msg_t msg, mouse_event_t *event)
{
    (void) event;
    if (msg == MSG_MOUSE_CLICK)
        picture_close (w, B_CANCEL);
}

/* --------------------------------------------------------------------------------------------- */

gboolean
picture_window_run (const char *path)
{
    g_autofree char *name = g_path_get_basename (path);
    int result;

    do
    {
        WDialog *dialog;
        int cols, lines;

        if (!picture_load (path))
            return FALSE;

        cols = MAX (window.cols, PICTURE_MIN_COLS) + 2;
        lines = window.lines + 2;
        dialog = dlg_create (TRUE, (LINES - lines) / 2, (COLS - cols) / 2, lines, cols,
                             WPOS_KEEP_DEFAULT, TRUE, dialog_colors, picture_callback, picture_mouse,
                             NULL, str_trunc (name, cols - 4));
        WIDGET (dialog)->mouse.forced_capture = TRUE;
        FRAME (dialog->bg)->single = TRUE;
        frame_set_footer (FRAME (dialog->bg), _ ("Enter: in a program"));
        result = dlg_run (dialog);
        widget_destroy (WIDGET (dialog));
        g_clear_pointer (&window.picture, mc_picture_unref);
        repaint_screen ();
    }
    while (result == PICTURE_RESIZED);

    return result != B_ENTER;
}

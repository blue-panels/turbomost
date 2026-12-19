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
};

static struct
{
    WDialog *dialog;  // NULL when there is no window
    picture_step_fn step;
    char *path;       // of the picture shown
    char *wanted;     // the path of the one to be shown when it comes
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

/* The picture of @path at most @max_cols by @max_lines cells of the terminal, its size in them;
   NULL if the terminal draws none or chafa cannot make it */
static mc_picture_t *
picture_fit (const char *path, int max_cols, int max_lines, int *cols_out, int *lines_out)
{
    g_autofree char *probe = NULL;
    g_autofree char *sixel = NULL;
    int cell_width, cell_height, width, height, cols, lines;
    gsize len;

    tty_cell_size (&cell_width, &cell_height);
    if (!tty_draws_pictures () || cell_width <= 0 || cell_height <= 0 || max_cols < 1 || max_lines < 1)
        return NULL;

    // chafa takes the size in cells, and its cells are not those of the terminal.
    probe = picture_sixel (path, PICTURE_PROBE, PICTURE_PROBE, TRUE, &len);
    if (probe == NULL)
        return NULL;
    picture_measure (probe, len, &width, &height);
    if (width < PICTURE_PROBE || height < PICTURE_PROBE)
        return NULL;

    sixel = picture_sixel (path, MAX (1, max_cols * cell_width * PICTURE_PROBE / width),
                           MAX (1, max_lines * cell_height * PICTURE_PROBE / height), FALSE, &len);
    if (sixel == NULL)
        return NULL;
    picture_measure (sixel, len, &width, &height);
    cols = (width + cell_width - 1) / cell_width;
    lines = (height + cell_height - 1) / cell_height;
    if (width <= 0 || height <= 0 || cols > max_cols || lines > max_lines)
        return NULL;
    *cols_out = cols;
    *lines_out = lines;
    return mc_picture_new_sixel (sixel, len, width, height);
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
picture_load (const char *path)
{
    const int max_cols = COLS - 6, max_lines = LINES - 6;

    if (max_cols < PICTURE_MIN_COLS || max_lines < 4)
        return FALSE;
    int cols, lines;
    // The one shown stays if another cannot be made.
    mc_picture_t *picture = picture_fit (path, max_cols, max_lines, &cols, &lines);

    if (picture == NULL)
        return FALSE;
    window.picture = picture;
    window.cols = cols;
    window.lines = lines;
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

mc_picture_t *
picture_thumbnail (const char *path, int max_cols, int max_lines, int *cols, int *lines)
{
    return picture_fit (path, max_cols, max_lines, cols, lines);
}

/* --------------------------------------------------------------------------------------------- */

static WRect
picture_place (void)
{
    const int cols = MAX (window.cols, PICTURE_MIN_COLS) + 2;
    const int lines = window.lines + 2;
    const WRect r = { (LINES - lines) / 2, (COLS - cols) / 2, lines, cols };

    return r;
}

/* --------------------------------------------------------------------------------------------- */

static void
picture_footer (const char *text)
{
    frame_set_footer (FRAME (window.dialog->bg), text != NULL ? text
                      : window.step != NULL ? _ ("Arrows: other  Enter: program")
                                            : _ ("Enter: in a program"));
}

/* --------------------------------------------------------------------------------------------- */

/* Put another picture into the window, or the same one after the screen changes its size. */
static gboolean
picture_change (const char *path)
{
    mc_picture_t *old = window.picture;
    g_autofree char *new_path = g_strdup (path);
    g_autofree char *name = g_path_get_basename (path);
    WRect r;

    if (!picture_load (path))
        return FALSE;

    g_free (window.path);
    window.path = g_steal_pointer (&new_path);
    r = picture_place ();
    (void) dlg_default_callback (WIDGET (window.dialog), NULL, MSG_RESIZE, 0, &r);
    frame_set_title (FRAME (window.dialog->bg), str_trunc (name, r.cols - 4));
    picture_footer (NULL);
    // The window may be smaller than it was. Drawing lets go of the old picture.
    do_refresh ();
    mc_picture_unref (old);
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

static void
picture_step (int direction)
{
    gboolean here = FALSE;
    char *path = window.step (direction, &here);

    if (path == NULL)
        return;
    g_free (window.wanted);
    window.wanted = path;
    if (here)
        (void) picture_window_arrived (path);
    else
    {
        picture_footer (_ ("Loading..."));
        widget_draw (WIDGET (window.dialog));
    }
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
        if (window.step != NULL && (parm == KEY_LEFT || parm == KEY_UP))
            picture_step (-1);
        else if (window.step != NULL && (parm == KEY_RIGHT || parm == KEY_DOWN))
            picture_step (1);
        else
            picture_close (w, parm == '\n' ? B_ENTER : B_CANCEL);
        return MSG_HANDLED;

    case MSG_RESIZE:
        if (!picture_change (window.path))
            picture_close (w, B_CANCEL);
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
picture_window_arrived (const char *path)
{
    if (window.dialog == NULL)
        return FALSE;
    if (g_strcmp0 (path, window.wanted) == 0)
    {
        g_autofree char *wanted = g_steal_pointer (&window.wanted);

        if (!picture_change (wanted))
        {
            picture_footer (_ ("It cannot be shown"));
            widget_draw (WIDGET (window.dialog));
        }
    }
    return TRUE;
}

/* --------------------------------------------------------------------------------------------- */

char *
picture_window_run (const char *path, picture_step_fn step)
{
    g_autofree char *name = g_path_get_basename (path);
    char *result = NULL;
    WRect r;

    if (!picture_load (path))
        return g_strdup (path);

    window.path = g_strdup (path);
    window.step = step;
    r = picture_place ();
    window.dialog = dlg_create (TRUE, r.y, r.x, r.lines, r.cols, WPOS_KEEP_DEFAULT, TRUE,
                                dialog_colors, picture_callback, picture_mouse, NULL,
                                str_trunc (name, r.cols - 4));
    WIDGET (window.dialog)->mouse.forced_capture = TRUE;
    FRAME (window.dialog->bg)->single = TRUE;
    picture_footer (NULL);
    if (dlg_run (window.dialog) == B_ENTER)
        result = g_strdup (window.path);
    widget_destroy (WIDGET (window.dialog));
    window.dialog = NULL;
    g_clear_pointer (&window.picture, mc_picture_unref);
    g_clear_pointer (&window.path, g_free);
    g_clear_pointer (&window.wanted, g_free);
    repaint_screen ();
    return result;
}

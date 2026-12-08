/* turbomost: choosing a skin. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include <string.h>

#include "lib/global.h"
#include "lib/mcconfig.h"
#include "lib/skin.h"
#include "lib/strutil.h"
#include "lib/tty/tty.h"
#include "lib/widget.h"

#include "skin-picker.h"

typedef struct
{
    WListbox *list;
    void (*apply) (void);
} skin_picker_t;

/* --------------------------------------------------------------------------------------------- */

static void
skin_load (skin_picker_t *picker, const char *name)
{
    if (g_strcmp0 (name, mc_skin__default.name) == 0)
        return;

    mc_skin_deinit ();
    // A skin the terminal cannot show is replaced by the default one.
    (void) mc_skin_init (name, NULL);
    dlg_set_default_colors ();
    input_set_default_colors ();
    scrollbar_set_look (picker->list->bar, &mc_skin_scrollbar_vert);
    picker->apply ();
    repaint_screen ();
}

/* --------------------------------------------------------------------------------------------- */

static cb_ret_t
skin_callback (Widget *w, Widget *sender, widget_msg_t msg, int parm, void *data)
{
    skin_picker_t *picker = DIALOG (w)->data.p;

    if (msg == MSG_NOTIFY && sender == WIDGET (picker->list) && parm != CK_Enter)
    {
        char *name = NULL;

        listbox_get_current (picker->list, &name, NULL);
        if (name != NULL)
            skin_load (picker, name);
        return MSG_HANDLED;
    }
    return dlg_default_callback (w, sender, msg, parm, data);
}

/* --------------------------------------------------------------------------------------------- */

void
skin_picker_run (void (*apply) (void))
{
    g_autofree char *previous = g_strdup (mc_skin__default.name);
    g_autoptr (GPtrArray) names = mc_skin_list ();
    skin_picker_t picker = { NULL, apply };
    int lines = MIN ((int) names->len, LINES - 6);
    int cols = 20;
    WDialog *dialog;

    if (lines < 1)
        return;
    for (guint i = 0; i < names->len; i++)
        cols = MAX (cols, str_term_width1 (g_ptr_array_index (names, i)) + 2);
    cols = MIN (cols, COLS - 4);

    // At the right, for the preview to be seen.
    dialog = dlg_create (TRUE, (LINES - lines - 2) / 2, MAX (0, COLS - cols - 6), lines + 2,
                         cols + 2, WPOS_KEEP_DEFAULT, TRUE, dialog_colors, skin_callback, NULL,
                         NULL, _ ("Skin"));
    dialog->data.p = &picker;
    picker.list = listbox_new (1, 1, lines, cols, FALSE, NULL);
    picker.list->quick_search = TRUE;
    picker.list->fuzzy_search = TRUE;
    for (guint i = 0; i < names->len; i++)
    {
        const char *name = g_ptr_array_index (names, i);

        listbox_add_item (picker.list, LISTBOX_APPEND_AT_END, 0, name, NULL, FALSE);
        if (strcmp (name, previous) == 0)
            listbox_set_current (picker.list, (int) i);
    }
    group_add_widget_autopos (GROUP (dialog), picker.list, WPOS_KEEP_ALL, NULL);

    if (dlg_run (dialog) == B_ENTER)
    {
        g_autoptr (GError) error = NULL;

        mc_config_set_string (mc_global.main_config, CONFIG_APP_SECTION, "skin",
                              mc_skin__default.name);
        if (!mc_config_save_file (mc_global.main_config, &error))
            message (D_ERROR, MSG_ERROR, "%s", _ ("Could not save the skin."));
    }
    else
        skin_load (&picker, previous);
    widget_destroy (WIDGET (dialog));
}

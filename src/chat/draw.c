/* turbomost: drawing the window of the chat: frames, layout, colors and the mouse. GPL-3.0-or-later, see COPYING. */

#include <config.h>

#include "src/chat/private.h"

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_has_keybar (const WRect *r)
{
    return r->cols >= BUTTONBAR_LABELS_NUM * 7 && r->lines >= 5;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_has_frames (void)
{
    const WRect *r = &WIDGET (chat.dlg)->rect;
    const int lines = r->lines - chat_has_keybar (r);

    return r->cols >= 36 && lines >= 10;
}

/* --------------------------------------------------------------------------------------------- */

/* The status stands at the right of the menu bar, and over it when it is long. */
void
chat_status (void)
{
    const WRect *r = &WIDGET (chat.dlg)->rect;
    const char *status = chat.session != NULL ? mm_session_status (chat.session)
        : chat.connection_error != NULL ? chat.connection_error : "turbomost (demo)";
    const int cols = MIN (str_term_width1 (status) + 2, r->cols);

    if (r->lines < 2 || cols < 3 || widget_get_state (WIDGET (chat.menu), WST_FOCUSED))
        return;

    tty_setcolor (STATUSBAR_COLOR);
    tty_fill_region (r->y, r->x + r->cols - cols, 1, cols, ' ');
    tty_gotoyx (r->y, r->x + r->cols - cols + 1);
    tty_print_string (str_fit_to_term (status, cols - 2, J_LEFT_FIT));
}

/* --------------------------------------------------------------------------------------------- */

static int
chat_frame_color (gboolean active)
{
    return active ? EDITOR_FRAME_ACTIVE_COLOR : EDITOR_FRAME_COLOR;
}

/* --------------------------------------------------------------------------------------------- */

/* The frame around @r, its title @skip columns in, after what stands there on the frame */
static void
chat_frame_after (const WRect *r, const char *title, gboolean active, int skip)
{
    tty_setcolor (chat_frame_color (active));
    tty_draw_box (r->y - 1, r->x - 1, r->lines + 2, r->cols + 2, TRUE);
    tty_gotoyx (r->y - 1, r->x + skip);
    tty_setcolor (chat.title_color);
    tty_print_string (str_trunc (title, r->cols - skip));
}

/* --------------------------------------------------------------------------------------------- */

static void
chat_frame (const Widget *w, const char *title, gboolean active)
{
    chat_frame_after (&w->rect, title, active, 0);
}

/* --------------------------------------------------------------------------------------------- */

static const char *
chat_composer_title (void)
{
    if (chat.showing_md)
        return " Preview ";
    if (chat.edit_id != NULL)
        return chat_saving_edit () ? " Saving edit " : " Edit message ";
    if (chat.showing_threads && !chat.thread_active)
        return " Open a thread to reply ";
    return chat.thread_active ? " Reply " : " Compose ";
}

/* --------------------------------------------------------------------------------------------- */

/* The names of the files on the bottom of the composer's frame */
static void
chat_draw_attached (const WRect *area)
{
    const GPtrArray *files = chat_attached ();
    g_autoptr (GString) line = g_string_new (" ");
    g_autofree char *remove = keymap_hint (chat_map, CK_Cancel, ": ", _ ("remove"));

    for (guint i = 0; i < files->len; i++)
    {
        g_autofree char *name =
            model_label (((const post_file_t *) g_ptr_array_index ((GPtrArray *) files, i))->name);

        g_string_append_printf (line, "%s%s %s", i != 0 ? ", " : "", chat.glyph_file, name);
    }
    g_string_append_printf (line, "  %s ", remove);
    tty_setcolor (chat.title_color);
    tty_gotoyx (area->y + area->lines, area->x);
    tty_print_string (str_trunc (line->str, area->cols));
}

/* --------------------------------------------------------------------------------------------- */

/* Whether the messages, the files or the members of the channel are on the screen */
static gboolean
chat_main_visible (void)
{
    return widget_get_state (WIDGET (chat.feed), WST_VISIBLE)
        || widget_get_state (WIDGET (chat.files), WST_VISIBLE)
        || widget_get_state (WIDGET (chat.threads), WST_VISIBLE)
        || widget_get_state (WIDGET (chat.members), WST_VISIBLE);
}

/* --------------------------------------------------------------------------------------------- */

/* What an empty table of files or members stands for */
void
chat_no_rows (void)
{
    const gboolean files = widget_get_state (WIDGET (chat.files), WST_VISIBLE);
    const WTable *table = files ? chat.files : chat.members;
    const WRect *r = &WIDGET (table)->rect;
    const char *text;
    int width;

    if (widget_get_state (WIDGET (chat.threads), WST_VISIBLE))
    {
        if (!chat_threads_empty ())
            return;
        text = tabset_get_current (chat.thread_tabs) == CHAT_THREADS_UNREAD
            ? _ ("No threads with unread replies") : _ ("You follow no threads");
        r = &WIDGET (chat.threads)->rect;
    }
    else if (files ? files_table_count () != 0
              : !widget_get_state (WIDGET (chat.members), WST_VISIBLE) || members_table_count () != 0)
        return;
    else
        text = files ? _ ("No files in the messages loaded")
        : chat.session != NULL && mm_session_members_busy (chat.session, chat.channel)
        ? _ ("Loading the members...") : _ ("No members known");
    width = str_term_width1 (text);
    if (r->lines < 3 || r->cols < width)
        return;
    tty_setcolor (EDITOR_NORMAL_COLOR);
    tty_gotoyx (r->y + r->lines / 2, r->x + (r->cols - width) / 2);
    tty_print_string (text);
}

/* --------------------------------------------------------------------------------------------- */

/* What is told on the frame under a feed: who is typing, at @x on */
static void
chat_draw_typing (const WRect *feed, const char *root_id, int x)
{
    g_autofree char *typing = chat_typing_text (root_id);
    g_autofree char *text = typing != NULL ? g_strdup_printf (" %s ", typing) : NULL;
    const int cols = feed->x + feed->cols - x;

    if (text == NULL || cols < 10)
        return;
    tty_setcolor (chat.title_color);
    tty_gotoyx (feed->y + feed->lines, x);
    tty_print_string (str_trunc (text, cols));
}

/* --------------------------------------------------------------------------------------------- */

/* Over the messages: the full name of a person, where the tree has a short one */
static const char *
chat_channel_title (void)
{
    if (chat.showing_threads)
        return "Threads";
    if (chat.channel == NULL)
        return "Messages";
    return chat.channel->title != NULL ? chat.channel->title : chat.channel->name;
}

/* --------------------------------------------------------------------------------------------- */

void
chat_lines (void)
{
    const WRect *r = &WIDGET (chat.dlg)->rect;
    const WRect *area = &WIDGET (chat.area)->rect;
    const gboolean tree_active = widget_get_state (WIDGET (chat.list), WST_FOCUSED);
    const gboolean list_active = widget_get_state (WIDGET (chat.threads), WST_FOCUSED);
    const gboolean channel_active = list_active || (!tree_active && !chat.thread_active);
    const gboolean thread_active = !tree_active && !list_active && chat.thread_active;
    const gboolean trace = chat_showing_trace () && !chat.showing_threads;
    const chat_server_t *server = chat_many_servers ()
        ? chat_server_of_session (trace ? chat_log_session () : chat.session) : NULL;
    const char *name = trace ? "Connection" : chat_channel_title ();
    const person_status_t status = trace || chat.showing_threads || chat.channel == NULL
        ? PERSON_UNKNOWN : chat_channel_status (chat.channel);
    const char *glyph = chat_status_glyph (status);
    g_autofree char *title = g_strdup_printf (" %s%s%s%s%s%s%s ", name, glyph != NULL ? " " : "",
                                              glyph != NULL ? glyph : "", glyph != NULL ? " " : "",
                                              chat_status_name (status), server != NULL ? " | " : "",
                                              server != NULL ? server->name : "");
    g_autofree char *tree_title = g_strdup_printf (" %s ", chat.team != NULL ? chat.team
                                                   : chat_many_servers () ? "Servers"
                                                   : chat.session != NULL ? "Channels" : "Core Team");

    int hint_end = 0;

    // The tables paint the frame under their bar: in the color of the frame they are in
    TABLE (chat.files)->scrollbar_color = chat_frame_color (channel_active);
    TABLE (chat.members)->scrollbar_color = chat_frame_color (channel_active);

    if (chat_has_frames ())
    {
        chat_frame (WIDGET (chat.list), tree_title, tree_active);
        if (chat_main_visible ())
        {
            // Around the header of the channel too, over the messages
            WRect around = WIDGET (chat.feed)->rect;
            const WRect *feed = &around;
            // The [i] of the channel stands before its name.
            const int skip = widget_get_state (WIDGET (chat.info_button), WST_VISIBLE)
                ? WIDGET (chat.info_button)->rect.cols : 0;
            const int glyph_x = skip + 2 + str_term_width1 (name);

            around.y -= chat.header_rows;
            around.lines += chat.header_rows;
            chat_frame_after (feed, title, channel_active, skip);
            // The line under the header, joined to the frame on both sides
            if (chat.header_rows != 0)
            {
                const int line_y = around.y + chat.header_rows - 1;

                tty_setcolor (chat_frame_color (channel_active));
                tty_draw_hline (line_y, around.x, mc_tty_frm[MC_TTY_FRM_HORIZ], around.cols);
                tty_gotoyx (line_y, around.x - 1);
                tty_print_char (mc_tty_frm[MC_TTY_FRM_LEFTMIDDLE]);
                tty_gotoyx (line_y, around.x + around.cols);
                tty_print_char (mc_tty_frm[MC_TTY_FRM_RIGHTMIDDLE]);
            }
            // The sign of a status in its color, where the title is whole
            if (glyph != NULL && skip + str_term_width1 (title) <= feed->cols)
            {
                tty_gotoyx (feed->y - 1, feed->x + glyph_x);
                tty_setcolor (chat.status_colors[status]);
                tty_print_string (glyph);
            }
        }
        if (widget_get_state (WIDGET (chat.thread_feed), WST_VISIBLE))
        {
            g_autofree char *back = keymap_hint (chat_map, CK_Cancel, ": ", "Back");
            g_autofree char *thread = g_strconcat (" Thread | ", back, " ", (char *) NULL);
            // The [i] of the thread stands before its title.
            const int skip = widget_get_state (WIDGET (chat.thread_info_button), WST_VISIBLE)
                ? WIDGET (chat.thread_info_button)->rect.cols : 0;

            chat_frame_after (&WIDGET (chat.thread_feed)->rect, thread, thread_active, skip);
        }
        chat_frame (WIDGET (chat.area), chat_composer_title (), !tree_active);
        if (chat_attached () != NULL && chat.edit_id == NULL)
            chat_draw_attached (area);
        if (chat.split_thread)
        {
            const WRect *other = &WIDGET (chat.thread_active ? chat.feed : chat.thread_feed)->rect;
            g_autofree char *tab = keymap_hint (chat_map, CK_Tab, ": ", chat.showing_threads ? "Threads" : chat.thread_active
                                                ? "Write in channel" : "Reply in thread");
            g_autofree char *hint = g_strconcat (" ", tab, " ", (char *) NULL);

            tty_setcolor (EDITOR_FRAME_COLOR);
            tty_gotoyx (other->y + other->lines, other->x);
            tty_print_string (str_trunc (hint, other->cols));
            hint_end = other->x + str_term_width1 (hint) + 1;
        }
        // The pane that cannot be written in has the key for it there first.
        if (chat_main_visible () && !chat.showing_threads)
            chat_draw_typing (&WIDGET (chat.feed)->rect, NULL,
                              chat.split_thread && chat.thread_active ? hint_end : WIDGET (chat.feed)->rect.x);
        if (widget_get_state (WIDGET (chat.thread_feed), WST_VISIBLE))
            chat_draw_typing (&WIDGET (chat.thread_feed)->rect, chat.thread_id,
                              chat.split_thread && !chat.thread_active ? hint_end : WIDGET (chat.thread_feed)->rect.x);
    }
    else
    {
        tty_setcolor (EDITOR_FRAME_COLOR);
        if (widget_get_state (WIDGET (chat.list), WST_VISIBLE))
            tty_draw_vline (r->y + 1, area->x - 1, mc_tty_frm[MC_TTY_FRM_VERT],
                           r->lines - 1 - chat_has_keybar (r));
        if (r->lines >= 4)
        {
            tty_draw_hline (area->y - 1, area->x, mc_tty_frm[MC_TTY_FRM_HORIZ], area->cols);
            tty_gotoyx (area->y - 1, area->x);
            tty_print_string (str_trunc (chat.thread_active ? " Thread " : title, area->cols));
        }
    }
}

/* --------------------------------------------------------------------------------------------- */

static int
chat_max_composer_lines (const WRect *r, int border, int header, int divider)
{
    return MAX (1, MIN (r->lines / 2 - 2 * border,
                        r->lines - header - divider - 2 * border - 1));
}

/* --------------------------------------------------------------------------------------------- */

static int
chat_clamp_tree_width (const WRect *r, int width)
{
    const int max_width = MAX (5, r->cols - 12);

    return CLAMP (width, MIN (12, max_width), max_width);
}

/* --------------------------------------------------------------------------------------------- */

/* Place a button on the top frame of the composer, its right end at x, if the title leaves room. */
static int
chat_place_button (WButton *button, int x, gboolean framed)
{
    const WRect *area = &WIDGET (chat.area)->rect;
    const int width = button_get_width (button);
    const int left = x - width;
    const gboolean fits = framed && left > area->x + str_term_width1 (chat_composer_title ());

    widget_set_visibility (WIDGET (button), fits);
    if (fits)
        widget_set_size (WIDGET (button), area->y - 1, left, 1, width);
    return left - 1;
}

/* F3 views the file in the list of files, and opens the thread elsewhere: its label tells which. */
static void
chat_keybar_files (gboolean files)
{
    static int shown = -1;

    if (chat.keybar == NULL || shown == (int) files)
        return;
    shown = (int) files;
    for (int key = 1; key <= BUTTONBAR_LABELS_NUM; key++)
        if (keybind_lookup_keymap_command (chat_map, KEY_F (key)) == CK_ChatThread)
            buttonbar_set_label (chat.keybar, key, files ? _ ("View") : _ ("Thread"), chat_map,
                                 WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

/* --------------------------------------------------------------------------------------------- */

void
chat_layout (void)
{
    const WRect *r = &WIDGET (chat.dlg)->rect;
    const gboolean keybar_visible = chat_has_keybar (r);
    const int body_lines = r->lines - keybar_visible;
    const int border = chat_has_frames () ? 1 : 0;
    const int header = r->lines >= 2 ? 1 : 0;
    const int divider = border != 0 ? 2 : r->lines >= 4 ? 1 : 0;
    const int list_width = r->cols >= 16 && r->lines >= 2
        ? (chat.tree_width > 0 ? chat_clamp_tree_width (r, chat.tree_width)
                               : MIN (LIST_COLS, r->cols / 3)) : 0;
    const int list_cols = list_width - 2 * border;
    const int left = list_width + (list_width > 0 && border == 0 ? 1 : 0);
    const int cols = r->cols - left - 2 * border;
    const gboolean list_visible = list_cols > 0;
    const gboolean split = chat.thread_id != NULL && border != 0 && cols >= 52;
    const int thread_cols = split
        ? CLAMP (chat.thread_width > 0 ? chat.thread_width : cols / 3, 24, cols - 26) : cols;
    const int main_cols = split ? cols - thread_cols - 2 : cols;
    const int main_x = r->x + left + border;
    const int thread_x = split ? main_x + main_cols + 2 : main_x;
    const int full_lines = body_lines - header - 2 * border;
    const int composer_cols = chat.thread_active ? thread_cols : main_cols;
    const int composer_x = chat.thread_active ? thread_x : main_x;
    const WRect *area = &WIDGET (chat.area)->rect;

    if (area->cols != composer_cols)
        widget_set_size (WIDGET (chat.area), area->y, composer_x, area->lines, composer_cols);

    const int area_lines = CLAMP (MAX (chat.composer_lines, textarea_visual_lines (chat.area)), 1,
                                  chat_max_composer_lines (r, border, header, divider));
    const int feed_lines = full_lines - divider - area_lines;
    const gboolean main_visible = feed_lines > 0 && (!chat.thread_active || split);
    const gboolean threads_visible = main_visible && chat.showing_threads;
    const gboolean channel_visible = main_visible && !chat.showing_threads;
    const gboolean feed_visible = channel_visible && chat.tab == CHAT_TAB_MESSAGES;
    const gboolean files_visible = channel_visible && chat.tab == CHAT_TAB_FILES;
    const gboolean members_visible = channel_visible && chat.tab == CHAT_TAB_MEMBERS;
    const gboolean thread_visible = feed_lines > 0 && chat.thread_id != NULL
        && (chat.thread_active || split);
    const int composer_y = r->y + body_lines - area_lines - border;
    // The header of the channel over its messages, its files or its members: a line, unless hidden
    // or there is none, or too little room
    const char *header_text = chat.channel != NULL ? chat.channel->header : NULL;
    // Not over the log of the connection, which is not of the channel
    // In a frame, under its line: not on a screen too narrow for frames
    const gboolean header_shown = channel_visible && border != 0 && !chat_showing_trace () && !chat.header_hidden
        && header_text != NULL
        && *header_text != '\0' && full_lines >= 12;
    int header_rows = 0;
    const int channel_rows = chat.thread_active ? full_lines : feed_lines;

    // What it shows, Markdown as a message is: set again only when it changes, so that it keeps
    // where it was scrolled to
    if (g_strcmp0 (header_shown ? header_text : NULL, chat.header_text) != 0)
    {
        g_free (chat.header_text);
        chat.header_text = header_shown ? g_strdup (header_text) : NULL;
        feed_set_preview (chat.header, chat.header_text);
    }
    // Its lines, as many as it takes up to six and a third of the room, and a line under it
    if (header_shown)
    {
        // Its rows made for the width, its height as it is, and where it was scrolled to kept
        const int top = feed_top (chat.header);

        widget_set_size (WIDGET (chat.header), r->y + header + border, main_x,
                         MAX (1, WIDGET (chat.header)->rect.lines), main_cols);
        header_rows = CLAMP (feed_rows (chat.header), 1, MAX (1, MIN (6, full_lines / 4))) + 1;
        // Two lines at least for the messages under it
        if (header_rows > channel_rows - 2)
            header_rows = channel_rows - 2 >= 2 ? channel_rows - 2 : 0;
        if (header_rows != 0)
        {
            widget_set_size (WIDGET (chat.header), r->y + header + border, main_x, header_rows - 1, main_cols);
            feed_set_top (chat.header, top);
        }
    }
    chat.header_rows = header_rows;

    chat.split_thread = split;
    widget_set_visibility (WIDGET (chat.keybar), keybar_visible);
    if (keybar_visible)
        widget_set_size (WIDGET (chat.keybar), r->y + body_lines, r->x, 1, r->cols);

    if ((!list_visible && widget_get_state (WIDGET (chat.list), WST_FOCUSED))
        || (!feed_visible && widget_get_state (WIDGET (chat.feed), WST_FOCUSED))
        || (!files_visible && widget_get_state (WIDGET (chat.files), WST_FOCUSED))
        || (!threads_visible && widget_get_state (WIDGET (chat.threads), WST_FOCUSED))
        || (!members_visible && widget_get_state (WIDGET (chat.members), WST_FOCUSED))
        || (!thread_visible && widget_get_state (WIDGET (chat.thread_feed), WST_FOCUSED)))
        widget_select (chat.showing_md ? WIDGET (chat.preview) : WIDGET (chat.area));

    widget_set_state (WIDGET (chat.list), WST_VISIBLE, list_visible);
    widget_set_visibility (WIDGET (chat.list->bar), list_visible);
    widget_set_state (WIDGET (chat.feed), WST_VISIBLE, feed_visible);
    widget_set_visibility (WIDGET (feed_scrollbar (chat.feed)), feed_visible);
    widget_set_state (WIDGET (chat.thread_feed), WST_VISIBLE, thread_visible);
    widget_set_visibility (WIDGET (feed_scrollbar (chat.thread_feed)), thread_visible);
    widget_set_visibility (WIDGET (feed_scrollbar (chat.preview)), chat.showing_md);
    if (list_visible)
        widget_set_size (WIDGET (chat.list), r->y + header + border, r->x + border,
                         full_lines, list_cols);
    // The statuses stand at its right edge.
    if (list_visible && chat.tree != NULL && list_cols != chat.tree_cols)
        chat_tree_refresh (chat_tree_current ());
    // Beside the thread the bar of the middle pane is on the frame between them; the thread is at
    // the edge of the screen, its bar inside, where the mouse finds it.
    TABLE (chat.files)->scrollbar_on_frame = split;
    TABLE (chat.members)->scrollbar_on_frame = split;
    threads_list_set_bar_on_frame (chat.threads, split);
    feed_set_bar_on_frame (chat.feed, split);
    widget_set_visibility (WIDGET (chat.files), files_visible);
    chat_keybar_files (files_visible && !chat.thread_active);
    widget_set_visibility (WIDGET (chat.header), header_rows != 0);
    widget_set_visibility (WIDGET (feed_scrollbar (chat.header)), header_rows != 0);
    if (files_visible)
        widget_set_size (WIDGET (chat.files), r->y + header + border + header_rows, main_x,
                         (chat.thread_active ? full_lines : feed_lines) - header_rows, main_cols + (split ? 1 : 0));
    widget_set_visibility (WIDGET (chat.threads), threads_visible);
    widget_set_visibility (WIDGET (threads_list_scrollbar (chat.threads)), threads_visible);
    if (threads_visible)
        widget_set_size (WIDGET (chat.threads), r->y + header + border, main_x,
                         chat.thread_active ? full_lines : feed_lines, main_cols);
    widget_set_visibility (WIDGET (chat.members), members_visible);
    if (members_visible)
        widget_set_size (WIDGET (chat.members), r->y + header + border + header_rows, main_x,
                         (chat.thread_active ? full_lines : feed_lines) - header_rows, main_cols + (split ? 1 : 0));
    if (main_visible)
        widget_set_size (WIDGET (chat.feed), r->y + header + border + header_rows, main_x,
                         (chat.thread_active ? full_lines : feed_lines) - header_rows, main_cols);
    if (thread_visible)
        widget_set_size (WIDGET (chat.thread_feed), r->y + header + border, thread_x,
                         chat.thread_active ? feed_lines : full_lines, thread_cols);
    widget_set_size (WIDGET (chat.area), composer_y, composer_x, area_lines, composer_cols);
    widget_set_size (WIDGET (chat.preview), composer_y, composer_x, area_lines, composer_cols);
    if (chat.showing_md)
    {
        widget_set_visibility (WIDGET (chat.preview), TRUE);
        widget_set_visibility (WIDGET (chat.area), FALSE);
    }
    else
    {
        widget_set_visibility (WIDGET (chat.area), TRUE);
        widget_set_visibility (WIDGET (chat.preview), FALSE);
    }

    {
        WTabset *tabs = chat.showing_threads ? chat.thread_tabs : chat.tabs;
        const int width = tabset_get_row_width (tabs);
        const person_status_t status = chat.showing_threads || chat.channel == NULL
            ? PERSON_UNKNOWN : chat_channel_status (chat.channel);
        // with the status after it, as " ● away"
        const int title = str_term_width1 (chat_channel_title ()) + 3
            + (status != PERSON_UNKNOWN ? 3 + str_term_width1 (chat_status_name (status)) : 0);
        const gboolean fits = main_visible && border != 0 && title + width + 1 <= main_cols;
        const int info_width = button_get_width (chat.info_button);
        // The [i] of the channel stands before its name.
        const gboolean info = fits && tabs == chat.tabs && chat.channel != NULL
            && title + info_width + width + 1 <= main_cols;
        const int tabs_x = main_x + main_cols - width - 1;

        widget_set_visibility (WIDGET (chat.tabs), fits && tabs == chat.tabs);
        widget_set_visibility (WIDGET (chat.thread_tabs), fits && tabs == chat.thread_tabs);
        widget_set_visibility (WIDGET (chat.info_button), info);
        if (fits)
            widget_set_size (WIDGET (tabs), r->y + header, tabs_x, 1, width);
        if (info)
            widget_set_size (WIDGET (chat.info_button), r->y + header, main_x, 1, info_width);
    }

    {
        const int width = button_get_width (chat.thread_info_button);
        // with room for some of the title after it
        const gboolean info = thread_visible && border != 0 && chat.channel != NULL
            && width + 10 <= thread_cols;

        widget_set_visibility (WIDGET (chat.thread_info_button), info);
        if (info)
            widget_set_size (WIDGET (chat.thread_info_button), r->y + header, thread_x, 1, width);
    }

    const int button_x =
        chat_place_button (chat.md_button, composer_x + composer_cols - 1, border != 0);

    (void) chat_place_button (chat.emoji_button, button_x, border != 0);
}

/* --------------------------------------------------------------------------------------------- */

static int
chat_button_pressed (WButton *button, int action)
{
    (void) action;
    if (button == chat.emoji_button)
        chat_pick_emoji ();
    else if (button == chat.info_button)
        chat_channel_info ();
    else if (button == chat.thread_info_button)
        chat_thread_info ();
    else
        chat_toggle_md ();
    return 0;
}

/* --------------------------------------------------------------------------------------------- */

static const int *
chat_button_colors (const Widget *w)
{
    chat.button_colors[DLG_COLOR_NORMAL] = w == CONST_WIDGET (chat.md_button) && chat.showing_md
        ? chat.title_color
        : w == CONST_WIDGET (chat.info_button) || w == CONST_WIDGET (chat.thread_info_button) ? chat.info_color
        : EDITOR_FRAME_ACTIVE_COLOR;
    return chat.button_colors;
}


/* --------------------------------------------------------------------------------------------- */

/* The header of the channel shown or hidden, for every channel, as kept in the settings */
void
chat_toggle_header (void)
{
    const int lines = WIDGET (chat.feed)->rect.lines;
    const int top = feed_top (chat.feed);

    chat.header_hidden = !chat.header_hidden;
    mc_config_set_bool (mc_global.main_config, CONFIG_APP_SECTION, "channel_header", !chat.header_hidden);
    chat_save_config ();
    chat_layout ();
    // The last line of the feed stays where it was: what was in sight at its end stays in sight.
    if (WIDGET (chat.feed)->rect.lines != lines)
        feed_set_top (chat.feed, top + lines - WIDGET (chat.feed)->rect.lines);
    widget_draw (WIDGET (chat.dlg));
}

/* --------------------------------------------------------------------------------------------- */

WButton *
chat_button_new (const char *text)
{
    WButton *button = button_new (0, 0, B_USER, NARROW_BUTTON, text, chat_button_pressed);

    // The composer keeps the focus, and Tab keeps to the panes.
    widget_set_options (WIDGET (button), WOP_SELECTABLE | WOP_WANT_HOTKEY, FALSE);
    WIDGET (button)->get_colors = chat_button_colors;
    return button;
}

/* --------------------------------------------------------------------------------------------- */

static gboolean
chat_widget_hit (const Widget *w, int x, int y)
{
    const WRect *r = &w->rect;

    return widget_get_state (w, WST_VISIBLE) && x >= r->x && x < r->x + r->cols && y >= r->y
        && y < r->y + r->lines;
}

/* --------------------------------------------------------------------------------------------- */

/* The frames take the mouse first. Whether they have to leave it to what is drawn on them. */
static gboolean
chat_over_control (int x, int y)
{
    WScrollBar *bars[] = { chat.list->bar, feed_scrollbar (chat.feed), threads_list_scrollbar (chat.threads),
                           feed_scrollbar (chat.thread_feed), feed_scrollbar (chat.preview) };

    for (guint i = 0; i < G_N_ELEMENTS (bars); i++)
        if (scrollbar_needed (bars[i]) && chat_widget_hit (WIDGET (bars[i]), x, y))
            return TRUE;
    return chat_widget_hit (WIDGET (chat.emoji_button), x, y)
        || chat_widget_hit (WIDGET (chat.md_button), x, y)
        || chat_widget_hit (WIDGET (chat.info_button), x, y)
        || chat_widget_hit (WIDGET (chat.thread_info_button), x, y);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_mouse (Widget *w, mouse_msg_t msg, mouse_event_t *event)
{
    const int border = chat_has_frames () ? 1 : 0;
    const WRect *area = &WIDGET (chat.area)->rect;
    const WRect *tree = &WIDGET (chat.list)->rect;
    const int tree_edge = tree->x + tree->cols;
    const int tree_width = tree_edge - w->rect.x + border;
    const WRect *thread = &WIDGET (chat.thread_feed)->rect;
    const int x = w->rect.x + event->x;
    const int y = w->rect.y + event->y;

    if (widget_get_state (WIDGET (chat.menu), WST_FOCUSED)
        || (msg == MSG_MOUSE_DOWN && y == w->rect.y && w->rect.lines >= 2))
    {
        event->result.abort = TRUE;
        return;
    }
    if (msg == MSG_MOUSE_MOVE)
    {
        feed_hover (chat.feed, x, y);
        return;
    }
    // A double click on the top of the frame of the channel shows or hides its header: the second
    // press soon after the first, at its place.
    if (msg == MSG_MOUSE_DOWN && (event->buttons & GPM_B_LEFT) != 0 && chat_main_visible ()
        && !chat.showing_threads && chat.channel != NULL && border != 0 && !chat_over_control (x, y)
        && !chat_widget_hit (WIDGET (chat.tabs), x, y))
    {
        const WRect *feed = &WIDGET (chat.feed)->rect;

        // Not its corners, which move the line to the tree and to the thread
        if (y == feed->y - 1 - chat.header_rows && x >= feed->x && x < feed->x + feed->cols)
        {
            const gint64 now = g_get_monotonic_time ();

            if (chat.title_click_time != 0 && y == chat.title_click_y && ABS (x - chat.title_click_x) <= 1
                && now - chat.title_click_time <= (gint64) double_click_speed * 1000)
            {
                chat.title_click_time = 0;
                chat_toggle_header ();
            }
            else
            {
                chat.title_click_time = now;
                chat.title_click_x = x;
                chat.title_click_y = y;
            }
            return;
        }
    }

    // The second click of a double one is for the message of the first, which has brought the
    // composer: another message, or the composer, may be under the mouse now.
    if (msg == MSG_MOUSE_DOWN && chat.click_post != NULL)
    {
        g_autofree char *id = g_steal_pointer (&chat.click_post);

        if ((event->buttons & GPM_B_LEFT) != 0 && y == chat.click_y && ABS (x - chat.click_x) <= 1
            && g_get_monotonic_time () - chat.click_time <= (gint64) double_click_speed * 1000)
        {
            chat_open_thread (chat_find_post (id));
            return;
        }
    }
    if (msg == MSG_MOUSE_DOWN && (event->buttons & GPM_B_LEFT) != 0 && !chat_over_control (x, y))
    {
        if (chat.split_thread)
        {
            WFeed *inactive = chat.thread_active ? chat.feed : chat.thread_feed;
            const WRect *other = &WIDGET (inactive)->rect;

            if (widget_get_state (WIDGET (inactive), WST_VISIBLE)
                && x >= other->x && x < other->x + other->cols
                && y >= other->y && y < other->y + other->lines
                && !(chat.thread_active && feed_reply_hit (chat.feed, x - other->x, y - other->y))
                && feed_link_at (inactive, x - other->x, y - other->y) == NULL)
            {
                const post_t *post;
                int top;

                post = feed_select_at (inactive, x - other->x, y - other->y);
                g_free (chat.click_post);
                chat.click_post = inactive == chat.feed && post != NULL ? g_strdup (post->id) : NULL;
                chat.click_time = g_get_monotonic_time ();
                chat.click_x = x;
                chat.click_y = y;
                // The composer comes under the feed: the message clicked stays under the mouse.
                top = feed_top (inactive);
                chat_save_draft ();
                chat_focus_composer (!chat.thread_active);
                if (y < other->y + other->lines)
                    feed_set_top (inactive, top);
                return;
            }
        }
        if ((chat.thread_active ? widget_get_state (WIDGET (chat.thread_feed), WST_VISIBLE)
                                : chat_main_visible ())
            && x >= area->x - border && x < area->x + area->cols + border
            && y < area->y && y >= area->y - 1 - border)
        {
            chat.resize = CHAT_RESIZE_COMPOSER;
            chat.resize_start = y;
            chat.resize_size = area->lines;
            return;
        }

        // The left frame of the thread beside the channel moves the line between them.
        if (chat.split_thread && widget_get_state (WIDGET (chat.thread_feed), WST_VISIBLE)
            && x == thread->x - 1
            && y >= thread->y - 1 && y < w->rect.y + w->rect.lines - chat_has_keybar (&w->rect))
        {
            chat.resize = CHAT_RESIZE_THREAD;
            chat.resize_start = x;
            chat.resize_size = thread->cols;
            return;
        }

        if (widget_get_state (WIDGET (chat.list), WST_VISIBLE)
            && x >= tree_edge && x <= tree_edge + border && y > w->rect.y)
        {
            chat.resize = CHAT_RESIZE_TREE;
            chat.resize_start = x;
            chat.resize_size = tree_width;
            return;
        }
    }
    if (chat.resize != CHAT_RESIZE_NONE && msg == MSG_MOUSE_DRAG)
    {
        if (chat.resize == CHAT_RESIZE_COMPOSER)
        {
            const int max_lines = chat_max_composer_lines (&w->rect, border, 1, 1 + border);
            const int lines = CLAMP (chat.resize_size + chat.resize_start - y, 1, max_lines);

            if (lines == area->lines)
                return;
            chat.composer_lines = lines;
        }
        else if (chat.resize == CHAT_RESIZE_THREAD)
        {
            // As chat_layout() has it, so that a drag past the end turns back at once
            const int cols = thread->cols + WIDGET (chat.feed)->rect.cols + 2;
            const int width = CLAMP (chat.resize_size - (x - chat.resize_start), 24, cols - 26);

            if (width == thread->cols)
                return;
            chat.thread_width = width;
        }
        else
        {
            const int width = chat_clamp_tree_width (&w->rect, chat.resize_size + x - chat.resize_start);

            if (width == tree_width)
                return;
            chat.tree_width = width;
        }

        chat_layout ();
        widget_draw (w);
        return;
    }
    if (chat.resize != CHAT_RESIZE_NONE && msg == MSG_MOUSE_UP)
    {
        chat.resize = CHAT_RESIZE_NONE;
        return;
    }

    dlg_default_mouse_callback (w, msg, event);
}

/* --------------------------------------------------------------------------------------------- */

const int *
chat_tab_colors (const Widget *w)
{
    static dlg_colors_t colors;

    (void) w;
    colors[DLG_COLOR_NORMAL] = chat_frame_color (TRUE);
    colors[DLG_COLOR_HOT_NORMAL] = colors[DLG_COLOR_NORMAL];
    colors[DLG_COLOR_SELECTED_NORMAL] = chat.title_color;
    colors[DLG_COLOR_SELECTED_FOCUS] = chat.title_color;
    return colors;
}

/* --------------------------------------------------------------------------------------------- */

const int *
chat_tree_colors (const Widget *w)
{
    (void) w;
    return chat.tree_colors;
}

/* --------------------------------------------------------------------------------------------- */

void
chat_free_glyphs (void)
{
    g_free (chat.glyph_closed);
    g_free (chat.glyph_open);
    g_free (chat.glyph_direct);
    g_free (chat.glyph_group);
    g_free (chat.glyph_public);
    g_free (chat.glyph_private);
    g_free (chat.glyph_file);
    g_free (chat.glyph_info);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_load_glyphs (void)
{
    chat_free_glyphs ();
    chat.glyph_closed = mc_skin_get ("widget-editor", "tree-closed-char", ">");
    chat.glyph_open = mc_skin_get ("widget-editor", "tree-open-char", "v");
    chat.glyph_direct = mc_skin_get ("widget-editor", "chat-direct-char", "@");
    chat.glyph_group = mc_skin_get ("widget-editor", "chat-group-char", "&");
    chat.glyph_public = mc_skin_get ("widget-editor", "chat-public-char", "#");
    chat.glyph_private = mc_skin_get ("widget-editor", "chat-private-char", "*");
    chat.glyph_file = mc_skin_get ("widget-editor", "chat-file-char", "+");
    chat.glyph_info = mc_skin_get ("widget-editor", "chat-info-char", "i");
    if (chat.info_button != NULL)
        button_set_text (chat.info_button, chat.glyph_info);
    if (chat.thread_info_button != NULL)
        button_set_text (chat.thread_info_button, chat.glyph_info);
}

/* --------------------------------------------------------------------------------------------- */

void
chat_load_colors (void)
{
    chat_hints_load_colors ();
    chat_status_load_colors ();
    const int current = skin_color ("chatcurrent", -1);

    chat.title_color = skin_color_on_plain ("chattitle", EDITOR_BOLD_COLOR);
    memcpy (chat.tree_colors, dialog_colors, sizeof (chat.tree_colors));
    chat.tree_colors[DLG_COLOR_NORMAL] = EDITOR_NORMAL_COLOR;
    chat.tree_colors[DLG_COLOR_HOT_NORMAL] = CORE_NORMAL_COLOR;
    chat.tree_colors[DLG_COLOR_FRAME] = EDITOR_FRAME_COLOR;
    chat.tree_colors[DLG_COLOR_TITLE] = chat.title_color;
    // Yellow on the plain background, unless the skin says otherwise
    {
        tty_color_pair_t yellow = { (char *) "yellow", (char *) tty_color_pair_background (EDITOR_NORMAL_COLOR),
                                    NULL, 0 };

        chat.unread_color = skin_color ("chatunread", tty_try_alloc_color_pair (&yellow, FALSE));
    }
    // The [i] of the channel yellow on its frame, unless the skin says otherwise
    {
        tty_color_pair_t yellow = { (char *) "yellow",
                                    (char *) tty_color_pair_background (EDITOR_FRAME_ACTIVE_COLOR), NULL, 0 };

        chat.info_color = skin_color ("chatinfo", tty_try_alloc_color_pair (&yellow, FALSE));
    }
    // The other ones grey
    {
        tty_color_pair_t gray = { (char *) "gray", (char *) tty_color_pair_background (EDITOR_NORMAL_COLOR),
                                  NULL, 0 };

        chat.quiet_color = skin_color ("chatunreadquiet", tty_try_alloc_color_pair (&gray, FALSE));
    }
    // Magenta for a channel with an alert of its own
    {
        tty_color_pair_t magenta = { (char *) "brightmagenta",
                                     (char *) tty_color_pair_background (EDITOR_NORMAL_COLOR), NULL, 0 };

        chat.alert_color = skin_color ("chatalert", tty_try_alloc_color_pair (&magenta, FALSE));
    }
    if (current >= 0)
    {
        chat.tree_colors[DLG_COLOR_SELECTED_FOCUS] = current;
        chat.tree_colors[DLG_COLOR_HOT_FOCUS] = current;
    }
    chat.tree_colors[DLG_COLOR_SELECTED_NORMAL] =
        skin_color ("chatcurrentquiet", chat.tree_colors[DLG_COLOR_SELECTED_NORMAL]);
    textarea_set_colors (chat.area, skin_color ("chatcompose", CORE_INPUT_COLOR),
                         skin_color ("chatcomposequiet", CORE_INPUT_UNCHANGED_COLOR));
}

/* --------------------------------------------------------------------------------------------- */

void
chat_apply_skin (void)
{
    chat_load_glyphs ();
    chat_load_colors ();
    feed_apply_skin (chat.feed);
    feed_apply_skin (chat.thread_feed);
    feed_apply_skin (chat.preview);
    feed_apply_skin (chat.header);
    threads_list_apply_skin (chat.threads, chat.unread_color);
    scrollbar_set_look (chat.list->bar, &mc_skin_scrollbar_vert);
    scrollbar_set_look (chat.area->scrollbar, &mc_skin_scrollbar_vert);
    scrollbar_set_look (chat.files->bar, &mc_skin_scrollbar_vert);
    scrollbar_set_look (chat.members->bar, &mc_skin_scrollbar_vert);
    scrollbar_set_look (chat.menu->bar, &mc_skin_scrollbar_vert);
    chat_tree_refresh (chat_tree_current ());
}

/* --------------------------------------------------------------------------------------------- */

WButtonBar *
chat_keybar_new (WDialog *dialog)
{
    static const struct
    {
        long command;
        const char *label;
    } actions[] = {
        { CK_Menu, N_ ("Menu") },        { CK_Search, N_ ("Search") },
        { CK_Delete, N_ ("Delete") },
        { CK_Help, N_ ("Help") },        { CK_ChatThread, N_ ("Thread") },
        { CK_Edit, N_ ("Edit") },        { CK_ChatReply, N_ ("Reply") },
        { CK_ChatEmoji, N_ ("Emoji") },  { CK_ChatPreview, N_ ("MD") },
        { CK_Quit, N_ ("Quit") },
    };
    WButtonBar *bar = buttonbar_new ();

    for (int key = 1; key <= BUTTONBAR_LABELS_NUM; key++)
    {
        const long command = keybind_lookup_keymap_command (chat_map, KEY_F (key));

        for (guint i = 0; i < G_N_ELEMENTS (actions); i++)
            if (actions[i].command == command)
                buttonbar_set_label (bar, key, _(actions[i].label), chat_map, WIDGET (dialog));
    }
    return bar;
}

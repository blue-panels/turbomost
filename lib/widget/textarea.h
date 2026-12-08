/** \file textarea.h
 *  \brief Header: WTextArea widget, a field of several lines
 */

#ifndef MC__WIDGET_TEXTAREA_H
#define MC__WIDGET_TEXTAREA_H

/*** typedefs(not structures) and defined constants **********************************************/

#include "lib/widget/scrollbar.h"

#define TEXTAREA(x) ((WTextArea *) (x))

/*** structures declarations (and typedefs of structures)*****************************************/

typedef struct WTextArea
{
    Widget widget;
    GPtrArray *lines;  // the text, one entry per line, without the newline
    int line;          // the line the cursor is on, from 0
    int point;         // the character of that line the cursor is on, from 0
    GArray *rows;      // visual rows, rebuilt for the current width
    int top;           // the first visual row drawn
    int cursor_row;
    int cursor_col;
    int mark_line;     // where the marked text begins; -1 when nothing is marked
    int mark_point;
    char charbuf[MB_LEN_MAX];  // the bytes of a character still coming in
    size_t charpoint;          // how many of them there are
    gboolean read_only;        // the cursor moves and the text is copied, never changed
    int focused_color, quiet_color;
    int content_width, full_rows;
    WScrollBar *scrollbar;
    gboolean scrollbar_pressed;
    gboolean scrollbar_on_frame;  // it lies on the column right of the field
    int scrollbar_color;
    char *placeholder;         // drawn dim while the field is empty, never its text; NULL for none
} WTextArea;

/*** declarations of public functions ************************************************************/

WTextArea *textarea_new (int y, int x, int lines, int cols, const char *text);
void textarea_move_end (WTextArea *area);
void textarea_set_text (WTextArea *area, const char *text);
char *textarea_get_text (const WTextArea *area);
void textarea_set_read_only (WTextArea *area, gboolean read_only);
void textarea_enable_scrollbar (WTextArea *area);
void textarea_set_scrollbar_on_frame (WTextArea *area, gboolean on_frame);
void textarea_set_scrollbar_color (WTextArea *area, int color);
int textarea_visual_lines (const WTextArea *area);
void textarea_set_colors (WTextArea *area, int focused, int quiet);
void textarea_set_placeholder (WTextArea *area, const char *text);

/* The marked text, and what is done to it. */
void textarea_mark (WTextArea *area, gboolean on);
char *textarea_get_marked (const WTextArea *area);
void textarea_delete_marked (WTextArea *area);

#endif

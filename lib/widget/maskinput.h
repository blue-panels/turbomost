/** \file maskinput.h
 *  \brief Header: WMaskInput widget, a field of digits in a fixed form, as 23:59 or 31.12.9999
 */

#ifndef MC__WIDGET_MASKINPUT_H
#define MC__WIDGET_MASKINPUT_H

/*** typedefs(not structures) and defined constants **********************************************/

#define MASK_INPUT(x) ((WMaskInput *) (x))

/*** structures declarations (and typedefs of structures)*****************************************/

/* The digits of the template are the places for digits, and each run of them is one number, which
   the template also gives the most of; the other characters stay. The least of each number is in
   another template of the same form. The owner gets MSG_NOTIFY on each change, with the number of
   the run changed and how it went past an end with the arrows: -1 under its least, 1 over its
   most, 0 for neither. */
typedef struct
{
    Widget widget;
    char *most;   // "23:59"
    char *least;  // "00:00"
    char *text;   // what is shown, of the same form
    int point;    // the place of the cursor, always on a digit
    int wrapped;  // how the last change by an arrow went past an end: -1, 0 or 1
} WMaskInput;

/*** declarations of public functions ************************************************************/

/* @least NULL for zeros; @text NULL for @least */
WMaskInput *mask_input_new (int y, int x, const char *most, const char *least, const char *text);
void mask_input_set_text (WMaskInput *in, const char *text);
const char *mask_input_get_text (const WMaskInput *in);
/* The number of the run @run, counted from 0 */
int mask_input_get_number (const WMaskInput *in, int run);
void mask_input_set_number (WMaskInput *in, int run, int value);

#endif

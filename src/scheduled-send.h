/* turbomost: turbomost --send-scheduled, with no screen. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_SCHEDULED_SEND_H
#define TURBOMOST_SCHEDULED_SEND_H

/* Send the messages kept here whose time came, and set the timer for the next one. The code of the
   end of the program: not 0 if one did not go. */
int scheduled_send_main (void);

#endif

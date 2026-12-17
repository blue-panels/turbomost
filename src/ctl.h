/* turbomost: turbomost ctl, the conversations from the command line. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_CTL_H
#define TURBOMOST_CTL_H

#include "lib/global.h"

/* turbomost ctl COMMAND ...: @argv[0] is "ctl". The code of the end of the program: 0 done, 1 not
   done, 2 not understood. */
int ctl_main (int argc, char **argv);

/* The time of WHEN in ms, from @now: HH:MM (the next one), DD.MM HH:MM, DD.MM.YYYY HH:MM,
   YYYY-MM-DD HH:MM, +15m, +2h, +1d, tomorrow HH:MM; -1 for one not understood */
gint64 ctl_parse_when (const char *when, GDateTime *now);

#endif

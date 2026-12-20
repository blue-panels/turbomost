/* turbomost: what --version and --help print. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_VERSION_H
#define TURBOMOST_VERSION_H

#include <stdio.h>

/* The version, the libraries it is built with and uses, and what it has */
void version_print (void);
/* The options, to @out */
void version_usage (FILE *out);

#endif

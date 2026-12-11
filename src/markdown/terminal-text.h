/* turbomost: text with the marks of a terminal, made into text and its attributes. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_TERMINAL_TEXT_H
#define TURBOMOST_TERMINAL_TEXT_H

#include "lib/global.h"

/* It knows nothing of Markdown nor of Lua: SGR, OSC 8 links and overstrikes in, text out. Any
   other mark of a terminal, and any other control character, is dropped. */

enum
{
    TT_BOLD = 1 << 0,
    TT_ITALIC = 1 << 1,
    TT_UNDERLINE = 1 << 2,
    TT_STRIKE = 1 << 3,
    TT_REVERSE = 1 << 4,
};

/* A color: TT_COLOR_NONE, 0..255 of the palette, or 0x1000000 | 0xRRGGBB */
#define TT_COLOR_NONE (-1)
#define TT_COLOR_RGB  0x1000000

typedef struct
{
    guint8 flags;  // TT_BOLD ...
    gint32 fg;
    gint32 bg;
} tt_attr_t;

typedef struct
{
    gsize first, end;  // bytes of the text
    char *target;
} tt_link_t;

typedef struct
{
    char *text;       // UTF-8, no control characters
    tt_attr_t *attrs; // one per byte of the text
    GArray *links;    // tt_link_t
} tt_line_t;

/* The lines of @text, split at its new lines; tt_line_t */
GPtrArray *tt_decode (const char *text);
void tt_line_free (gpointer line);

#endif

/* turbomost: Markdown drawn by lua-markdown of mcommander. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_MARKDOWN_RENDERER_H
#define TURBOMOST_MARKDOWN_RENDERER_H

#include "lib/global.h"

/* One Lua state for the program, with the engine loaded once. It has no io and no os: what it
   draws are messages of others. */
typedef struct md_renderer md_renderer_t;

/* The engine is in @lib_dir, as lua-markdown has it: document.lua, block/, ... */
md_renderer_t *md_renderer_new (const char *lib_dir, GError **error);
/* The text drawn for @width columns: lines of text with the marks of a terminal in them, SGR,
   OSC 8 and overstrikes, as the viewer of mc shows them. NULL with @error set if it failed. */
char *md_renderer_render (md_renderer_t *renderer, const char *markdown, int width, GError **error);
void md_renderer_free (md_renderer_t *renderer);

#endif

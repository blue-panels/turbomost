/* turbomost: a Mattermost client on the widgets of bluerig.  GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_KEYMAP_H
#define TURBOMOST_KEYMAP_H

#include "lib/global.h"
#include "lib/keybind.h"

/* Commands the library has no names for, in the order keymap_load () registers them. */
enum
{
    CK_ChatThread = CK_PluginFirst,
    CK_ChatReply,
    CK_ChatEmoji,
    CK_ChatPreview,
    CK_ChatNewLine,
};

extern const global_keymap_t *chat_map;
extern const global_keymap_t *feed_map;

void keymap_load (void);
void keymap_free (void);
#endif

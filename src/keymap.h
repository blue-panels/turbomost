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
    CK_ChatNextUnread,
    CK_ChatSkin,
    CK_ChatLog,
    CK_ChatNotifications,
    CK_ChatSearchAll,
    CK_ChatAttach,
    CK_ChatPaste,
    CK_ChatOpenFile,
    CK_ChatFiles,
    CK_ChatSignIn,
    CK_ChatRemoveServer,
    CK_ChatJoin,
    CK_ChatNewChannel,
    CK_ChatDirect,
    CK_ChatLeave,
    CK_ChatNotifyRules,
    CK_ChatPin,
    CK_ChatMembers,
    CK_ChatBack,
    CK_ChatForward,
    CK_ChatNewMessages,
    CK_ChatReact,
    CK_ChatThreads,
    CK_ChatFollow,
    CK_ChatMyStatus,
    CK_ChatMarkUnread,
    CK_ChatViewFile,
    CK_ChatSchedule,
    CK_ChatScheduled,
    CK_ChatCopyLink,
    CK_ChatCopyThreadLink,
    CK_ChatCopyChannelLink,
    CK_ChatChannelInfo,
    CK_ChatEditHeader,
    CK_ChatShowHeader,
    CK_ChatMentions,
    CK_ChatPinPost,
    CK_ChatSavePost,
    CK_ChatPinned,
    CK_ChatSaved,
};

extern const global_keymap_t *chat_map;
extern const global_keymap_t *feed_map;
extern const global_keymap_t *emoji_map;

typedef struct
{
    long command;
    const char *text;
} keymap_help_t;

void keymap_load (void);
void keymap_free (void);

/* One line per command that has a key. A NULL text ends the list. */
char *keymap_help (const global_keymap_t *keymap, const keymap_help_t *items);
/* "Key<separator>text", or the text alone if the command has no key. */
char *keymap_hint (const global_keymap_t *keymap, long command, const char *separator,
                   const char *text);
#endif

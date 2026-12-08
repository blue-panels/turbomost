/* turbomost: the notifications of all conversations. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_NOTIFY_WINDOW_H
#define TURBOMOST_NOTIFY_WINDOW_H

#include "model.h"

typedef struct
{
    channel_t *channel;  // NULL for one that is not loaded
    char *id;
    const char *server;
    notify_t rule;
    char *sound;         // as in sound.h, NULL for that of all
} notify_entry_t;

/* What the window changes; each change is to be kept at once. */
typedef struct
{
    void (*set_common) (notify_t rule);            // for those with no rule of their own
    void (*set_rule) (const notify_entry_t *entry);
    void (*set_own_sound) (const notify_entry_t *entry);
    char *(*get_sound) (void);                      // as in sound.h
    void (*set_sound) (const char *sound);
} notify_actions_t;

/* The entries are notify_entry_t, put in order here. Returns the channel to go to, or NULL. */
channel_t *notify_window_run (GPtrArray *entries, gboolean servers, notify_t common,
                              const channel_t *current,
                              const notify_actions_t *actions);
notify_entry_t *notify_entry_new (channel_t *channel, const char *id, const char *server,
                                  notify_t rule, const char *sound);
void notify_entry_free (gpointer entry);

#endif

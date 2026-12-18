/* turbomost: messages this program sends later itself, where the server cannot. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_SCHEDULED_QUEUE_H
#define TURBOMOST_SCHEDULED_QUEUE_H

#include "lib/global.h"

#include "model.h"

/* The messages kept here, scheduled_t by the time, local; NULL for none or a file not read */
GPtrArray *scheduled_queue_read (void);
/* One more, with copies of @files (post_file_t with their data); its ID, NULL if not saved */
char *scheduled_queue_add (const char *host, const char *channel_id, const char *root_id, const char *message,
                           const GPtrArray *files, gint64 at_ms);
/* Another text, NULL for the one it has now, or time, -1 for the one it has; with another time the
   error, if any, goes. FALSE if there is no such one, or it is being sent. */
gboolean scheduled_queue_change (const char *id, const char *message, gint64 at_ms);
/* Take one away, with its files; not one being sent */
gboolean scheduled_queue_remove (const char *id);
/* Only one sends them at a time: the lock of the one sending, -1 if another one has it. Those taken
   and left by one that stopped are taken again by the next one. */
#define SCHEDULED_QUEUE_BUSY (-2)  // another one sends them; -1 for a lock that could not be had
int scheduled_queue_sender_lock (void);
void scheduled_queue_sender_unlock (int fd);
/* Whether one sends them now */
gboolean scheduled_queue_sending (void);
/* Those whose time came, taken now to be sent, by the one with the lock of the sender; of @host, or
   of all servers for NULL ("" is the demo). @failed: the queue could not be read or written. */
GPtrArray *scheduled_queue_take_due (const char *host, gint64 now_ms, gboolean *failed);
/* One taken was sent and goes, or with @error it stays, not taken. FALSE if the queue could not be
   written: then it stays taken, and is sent again with the same pending ID, which the server
   knows. */
gboolean scheduled_queue_done (const char *id, const char *error);
/* One taken that could not go for a while, as with no connection, is tried again; after @most tries
   it stops with @error. FALSE if the queue could not be written. */
gboolean scheduled_queue_retry (const char *id, const char *error, int most);
/* One taken that could not go now stays as it was, for another try */
void scheduled_queue_release (const char *id);
/* Those whose time went by before @now_ms stop with @error: they are not sent unasked; @held is their
   count. FALSE if the queue could not be read or written. */
gboolean scheduled_queue_hold_late (gint64 now_ms, const char *error, guint *held);
/* Put on, change or take off what wakes turbomost --send-scheduled for the nearest one: a timer of
   systemd for the user, or a line of crontab with the setting scheduler = cron. FALSE if there is
   none, so that they go only while the program runs. */
gboolean scheduled_queue_wake (void);
/* This program, for a timer to run with --send-scheduled; NULL if it is not known */
char *scheduled_queue_program (void);
/* Take off the timer of systemd and the line of cron: nothing outside sends them */
void scheduled_queue_unwake (void);
typedef enum
{
    SCHEDULED_WAKER_NONE,     // only the program while it runs sends them
    SCHEDULED_WAKER_SYSTEMD,  // a timer of systemd for the user
    SCHEDULED_WAKER_CRON,     // a line of crontab
} scheduled_waker_t;

/* What sends them while the program is closed, as it is now, and for a timer of systemd when it
   runs next (@next_ms, 0 if not known); nothing is changed */
scheduled_waker_t scheduled_queue_waker (gint64 *next_ms);
/* The file of the queue */
char *scheduled_queue_path (void);
/* Whether the last scheduled_queue_wake() had something to wake with */
gboolean scheduled_queue_woken (void);

#endif

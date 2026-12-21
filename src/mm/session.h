/* turbomost: asynchronous Mattermost REST session. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_MM_SESSION_H
#define TURBOMOST_MM_SESSION_H

#include "src/model.h"

typedef struct mm_session_t mm_session_t;

typedef enum
{
    MM_STATUS,
    MM_TRACE,
    MM_CHANNELS,
    MM_HISTORY,
    MM_OLDER_HISTORY,
    MM_EDITED,
    MM_EDIT_FAILED,
    MM_REACT_FAILED,
    MM_FOUND,
    MM_FILE,
    MM_CHOICES,
    MM_NOTICE,         // a message to notify of
    MM_OPENED,         // a channel joined, made or asked for
    MM_CHANNEL_FAILED, // one that could not be joined, made or left
    MM_PEOPLE,         // the members of a channel came, or did not
    MM_COMMANDS_CAME,   // the slash commands asked for
    MM_OUTSIDERS_CAME,  // the people not in a channel asked for
    MM_COMMAND_FAILED,  // one that was not run
    MM_GOTO,            // a command leads somewhere
    MM_STATUSES_CHANGED, // who is here
    MM_TYPING,          // who is typing
    MM_THREADS_CHANGED, // the threads followed, or what is not read in them
    MM_SCHEDULED_CHANGED, // the messages to be sent later
    MM_SCHEDULE_FAILED, // one could not be put off or changed: mm_session_refused() tells which
    MM_SCHEDULE_KEPT,   // one sent now is still put off on the server, and would be sent again
    MM_LOCATED,        // where a message asked for is, or that it is not to be found
    MM_POST,
} mm_event_t;

typedef struct
{
    channel_t *channel;
    post_t *post;
} mm_found_t;

typedef struct
{
    const char *title;
    const char *body;  // in the markup of the desktop
    const char *post_id;
    const char *root_id;
} mm_notice_t;

/* A command that was not run */
typedef struct
{
    const char *text;
    const char *root_id;  // of the thread it was written in, NULL for none
    gboolean unknown;     // the server has no such one
    const GPtrArray *files; // post_file_t with their data, of a message not put off; NULL for none
} mm_refused_t;

/* A public channel or a user found */
typedef struct
{
    char *id;
    char *label;
} mm_choice_t;

// Called by the UI thread through the HTTP worker's select channel.
typedef void (*mm_event_fn) (mm_event_t event, channel_t *channel, void *data);

mm_session_t *mm_session_new (const char *host, const char *token_file, const char *cache_dir,
                              mm_event_fn notify, void *data, GError **error);
void mm_session_free (mm_session_t *session);

const GPtrArray *mm_session_channels (const mm_session_t *session);
/* Changes when channels come or go. MM_CHANNELS tells of that. */
guint mm_session_version (const mm_session_t *session);
/* The names of the teams by their IDs */
GHashTable *mm_session_teams (const mm_session_t *session);
const GPtrArray *mm_session_trace (const mm_session_t *session);
const char *mm_session_status (const mm_session_t *session);
/* Whether new messages come */
gboolean mm_session_online (const mm_session_t *session);
/* Whether it can be asked for anything */
gboolean mm_session_ready (mm_session_t *session);

/* Look for people, or for public channels, which with no term are all there. MM_CHOICES tells of
   the results. */
void mm_session_find (mm_session_t *session, gboolean people, const char *term);
/* mm_choice_t; busy while more may come */
const GPtrArray *mm_session_choices (const mm_session_t *session, gboolean *busy);
/* MM_OPENED or MM_CHANNEL_FAILED tells how these end. */
void mm_session_join (mm_session_t *session, const char *channel_id);
void mm_session_direct (mm_session_t *session, const char *user_id);
void mm_session_create (mm_session_t *session, const char *team_id, const char *name,
                        gboolean private_channel);
/* The channel goes from the list, MM_CHANNEL_FAILED tells that it does not. */
void mm_session_leave (mm_session_t *session, channel_t *channel);
/* Change what the channel is about; FALSE if it cannot be asked now. MM_CHANNELS tells when
   channel->header is the new one. */
gboolean mm_session_set_header (mm_session_t *session, channel_t *channel, const char *header);
/* The name of a team in addresses, "core-team", of its ID, or of any team of the user for NULL;
   NULL if it is not known */
char *mm_session_team_name (const mm_session_t *session, const char *team_id);
/* Ask for the members of a channel again. MM_PEOPLE tells when channel->members has them, or
   that they did not come. */
void mm_session_members (mm_session_t *session, channel_t *channel);
/* The people of the team of a channel who are not in it and have @word in their names, member_t by
   name. NULL until they come, MM_OUTSIDERS_CAME tells of that; none in a conversation with people. */
const GPtrArray *mm_session_outsiders (mm_session_t *session, const channel_t *channel, const char *word);
/* Whether the members of the channel are asked for */
gboolean mm_session_members_busy (const mm_session_t *session, const channel_t *channel);
/* The channel not read from @post on, and kept so while it is shown. FALSE if it cannot be asked now;
   MM_CHANNELS tells of the change. */
gboolean mm_session_mark_unread (mm_session_t *session, channel_t *channel, const post_t *post);
/* Whether the server sends messages later: it has the feature, and a license for it */
gboolean mm_session_schedules (const mm_session_t *session);
/* The messages to be sent later, scheduled_t by the time; NULL until they came */
const GPtrArray *mm_session_scheduled (const mm_session_t *session);
/* Put a message off until @at_ms, with its files sent first. FALSE if it cannot be asked now. */
gboolean mm_session_schedule (mm_session_t *session, channel_t *channel, const char *message,
                              const char *root_id, const GPtrArray *files, gint64 at_ms);
/* Another text or time for one of them; FALSE if it cannot be asked now */
gboolean mm_session_reschedule (mm_session_t *session, const char *id, const char *message, gint64 at_ms);
/* Take one away; FALSE if it cannot be asked now */
gboolean mm_session_unschedule (mm_session_t *session, const char *id);
/* Send one now and take it away; FALSE if it cannot be asked now */
gboolean mm_session_send_scheduled (mm_session_t *session, const char *id);
/* The slash commands of a channel, command_t by name. NULL until they come, MM_COMMANDS_CAME tells
   of that */
const GPtrArray *mm_session_commands (mm_session_t *session, const channel_t *channel);
/* Run a command, with the slash and its arguments. FALSE if it cannot be asked now;
   MM_COMMAND_FAILED tells that it was not run. */
gboolean mm_session_command (mm_session_t *session, channel_t *channel, const char *text, const char *root_id);
/* What MM_COMMAND_FAILED tells of */
const mm_refused_t *mm_session_refused (const mm_session_t *session);
/* The address MM_GOTO tells of: a whole one, or one of the server that begins with a slash */
const char *mm_session_goto (const mm_session_t *session);
/* Who is here: PERSON_UNKNOWN for a bot, or for one not asked about */
person_status_t mm_session_person_status (const mm_session_t *session, const char *id);
person_status_t mm_session_own_status (const mm_session_t *session);
/* Ask about the user and those written to: once in a minute, or @now. MM_STATUSES_CHANGED tells of
   news. FALSE if it is not time to, or they are asked about already */
gboolean mm_session_load_statuses (mm_session_t *session, gboolean now);
/* The same for the members of a channel, at once */
void mm_session_load_member_statuses (mm_session_t *session, channel_t *channel);
/* FALSE if it cannot be asked now */
gboolean mm_session_set_status (mm_session_t *session, person_status_t status);
/* The names of those typing in a channel, or in a thread of it; they are the session's */
GPtrArray *mm_session_typing (mm_session_t *session, const channel_t *channel, const char *root_id);
gboolean mm_session_anyone_typing (mm_session_t *session);
/* Tell the others that the user types; once in a few seconds, however often it is called */
void mm_session_send_typing (mm_session_t *session, const channel_t *channel, const char *root_id);
/* Ask for the threads the user follows, the newest ones. MM_THREADS_CHANGED tells of them. */
void mm_session_load_threads (mm_session_t *session);
/* thread_t, the newest first; NULL where the server has none */
const GPtrArray *mm_session_threads (const mm_session_t *session);
/* The replies of a thread are read, up to the time of one; @again although it was asked before */
void mm_session_read_thread (mm_session_t *session, const char *id, gint64 until_ms, gboolean again);
/* What mentions the user: @name and the words of the settings; the first name, found as it is
   written, in @first. NULL before the user is known */
const GPtrArray *mm_session_mention_words (const mm_session_t *session, const char **first);
/* The names of the custom emoji of the server, as far as they came */
const GPtrArray *mm_session_custom_emoji (const mm_session_t *session);
/* Pin a message to its channel, or unpin it; save it for the user, or not. At once here, and back
   if the server refuses. FALSE if it cannot be asked now, or the change before is on its way */
gboolean mm_session_pin (mm_session_t *session, const channel_t *channel, const post_t *post, gboolean pin);
gboolean mm_session_save (mm_session_t *session, const post_t *post, gboolean save);
/* The messages pinned to a channel, those the user saved: found as by a search, MM_FOUND tells of
   them. FALSE if they cannot be asked for now */
gboolean mm_session_pinned (mm_session_t *session, channel_t *channel);
gboolean mm_session_saved (mm_session_t *session);
/* The thread @id is not read from @post on, a reply or its first message. It stays so while it
   is open, until mm_session_thread_opened; MM_THREADS_CHANGED tells of it. FALSE if it cannot be asked now */
gboolean mm_session_thread_unread (mm_session_t *session, const char *id, const post_t *post);
/* A thread is opened, or closed: the one marked unread is read as any other */
void mm_session_thread_opened (mm_session_t *session);
/* Follow the thread of a message, or do not any more. FALSE if it cannot be asked now */
gboolean mm_session_follow (mm_session_t *session, const channel_t *channel, const char *id, gboolean follow);
/* The short name of a person, NULL if it is not known */
const char *mm_session_person (const mm_session_t *session, const char *id);
/* Ask where a message is. MM_LOCATED tells of the answer. */
void mm_session_locate (mm_session_t *session, const char *post_id);
/* The channel of the message MM_LOCATED told of, NULL if it was not found; with the ID of the
   message asked for, and the first one of its thread, NULL for none */
const char *mm_session_located (const mm_session_t *session, const char **post_id, const char **root_id);
/* Search all teams. Empty terms drop what was found. MM_FOUND tells of the results. */
void mm_session_search (mm_session_t *session, const char *terms);
/* The messages that mention the user, newest first, in place of what was found before: by @name,
   the words of the settings, the first name if it is one and @group of the groups of the user;
   mm_session_found () has them as they come. FALSE if the server cannot be asked now. */
gboolean mm_session_mentions (mm_session_t *session);
/* The requests of the last search or mentions that failed: what was found is not all */
guint mm_session_search_failed (const mm_session_t *session);
/* The search under way is given up: its requests not yet sent are not; what it found stays. */
void mm_session_search_stop (mm_session_t *session);
/* mm_found_t, the newest first; busy while more may come */
const GPtrArray *mm_session_found (const mm_session_t *session, gboolean *busy);
/* The text of a notification: a short message whole, the beginning of a longer one */
char *mm_notice_body (const char *author, const char *text);
/* What MM_NOTICE tells of */
const mm_notice_t *mm_session_notice (const mm_session_t *session);
/* For the channels with no rule of their own. NOTIFY_DEFAULT is direct messages and mentions. */
void mm_session_set_notify_rule (mm_session_t *session, notify_t rule);
/* Whether to notify of a message. The text may be NULL if it is not known. */
gboolean mm_session_notifies (const mm_session_t *session, const channel_t *channel,
                              const char *text, gboolean mentioned);
void mm_session_resume (mm_session_t *session);
/* The user is at a channel: the commands in a conversation with people are those of its team. */
void mm_session_visit (mm_session_t *session, const channel_t *channel);
void mm_session_select (mm_session_t *session, channel_t *channel);
void mm_session_older (mm_session_t *session, channel_t *channel);
void mm_session_thread (mm_session_t *session, channel_t *channel, const char *root_id);
gboolean mm_session_owns_post (const mm_session_t *session, const post_t *post);
gboolean mm_session_edit (mm_session_t *session, channel_t *channel, const char *post_id,
                          const char *message);
/* Send a message with files (post_file_t with data), which it copies. */
gboolean mm_session_send_files (mm_session_t *session, channel_t *channel, const char *message,
                                const char *root_id, const GPtrArray *files);
/* Get a file into a new file at the path. MM_FILE tells that it is there. */
gboolean mm_session_download (mm_session_t *session, const char *file_id, const char *path);
/* The path of the download MM_FILE tells of */
const char *mm_session_downloaded (const mm_session_t *session);
/* Add or take away a reaction of the user, shown at once. MM_REACT_FAILED tells that the server
   did not take it. FALSE if it cannot be asked now */
gboolean mm_session_react (mm_session_t *session, channel_t *channel, const char *post_id,
                           const char *name, gboolean added);
gboolean mm_session_delete (mm_session_t *session, channel_t *channel, const char *post_id);
gboolean mm_session_send (mm_session_t *session, channel_t *channel, const char *message,
                          const char *root_id);

#endif

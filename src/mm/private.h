/* turbomost: what the parts of the Mattermost session share. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_MM_PRIVATE_H
#define TURBOMOST_MM_PRIVATE_H

#include <string.h>

#include "src/fuzzy.h"
#include "src/mm/api.h"
#include "src/mm/json.h"
#include "src/mm/session.h"
#include "src/net/http-worker.h"
#include "src/net/ws-worker.h"

#define NOTICE_CHARS 298  // of a message shown whole in a notification
#define MM_MEMBERS_PAGE 200  // members asked for at once, the most the server gives
#define MM_MEMBERS_PAGES 50  // pages of members at most

typedef enum
{
    MM_ME,
    MM_TEAMS,
    MM_TEAM_CHANNELS,
    MM_MEMBERS,
    MM_USERS,
    MM_POSTS,
    MM_BEFORE,
    MM_SYNC,
    MM_THREAD,
    MM_SEND,
    MM_EDIT,
    MM_DELETE,
    MM_REACT,
    MM_UNREACT,
    MM_VIEW,
    MM_STATUSES,
    MM_SET_STATUS,
    MM_COMMANDS,
    MM_COMMAND,
    MM_PERSON,         // one known by the name, to write to
    MM_CHANNEL_NAME,   // a channel known by the name, to be opened
    MM_CONFIG,         // whether the server has threads to follow
    MM_THREADS,
    MM_THREAD_READ,
    MM_THREAD_UNREAD,  // from a reply on
    MM_FOLLOW,
    MM_UNFOLLOW,
    MM_SEARCH,
    MM_RELIST,         // the channels after a break of the connection
    MM_MEMBER,         // whether the user is in a channel
    MM_CHANNEL,
    MM_FIND_CHANNELS,
    MM_FIND_PEOPLE,
    MM_JOIN,
    MM_CREATE,
    MM_DIRECT,
    MM_LEAVE,
    MM_HEADER,         // the header of a channel changed
    MM_LOCATE,         // the channel of a message
    MM_CHANNEL_USERS,  // the members of a channel, a page at a time
    MM_OUTSIDERS,      // the people of the team not in a channel, by a word of their names
    MM_UNREAD,         // a channel not read from a message on
    MM_SCHEDULED,      // the messages to be sent later, of a team
    MM_SCHEDULE,       // one more of them
    MM_RESCHEDULE,     // one of them changed
    MM_UNSCHEDULE,     // one of them taken away
    MM_GROUPS,         // the groups of the user, for the mentions of them
    MM_MENTION_ME,     // the user again, for the words that mention the user now
    MM_SAVED_IDS,      // the messages the user saved
    MM_PIN,            // a message pinned to its channel
    MM_UNPIN,
    MM_SAVE,           // a message saved by the user
    MM_UNSAVE,
    MM_EMOJI,          // a page of the custom emoji of the server
} mm_operation_t;

typedef struct
{
    mm_operation_t operation;
    char *path;
    char *body;
    char *team_id;
    char *post_id;
    char *reaction;    // the name of it
    char *scheduled_id; // of a message sent now in place of later: it goes once this one is sent
    GPtrArray *files;   // post_file_t with their data, of a message put off, for its refusal
    gboolean unknown;  // the server does not know what was asked for
    gboolean denied;   // it will not give it another time either
    gint64 asked_at;   // the time of it
    char *channel_id;  // of a channel not in the list
    gboolean open;     // it when it is
    gboolean announce; // it for what was posted there
    char *notice;      // which is this
    char *edit_base;
    char *team;
    char *mention;      // the word a search for mentions is of, NULL for another search
    gboolean paged;     // a list asked for a page at a time, with "&page=" last in the path
    guint told;         // the events of saves before a list of them was asked for
    gboolean was;       // pinned or saved before it, as the server has it: so again if refused
    gboolean exact;     // it is the first name, found as it is written
    channel_t *channel;
    guint epoch;
    guint search;
    guint page;
    GPtrArray *people; // member_t of the pages before
    post_t *pending;
    // Posts that arrived while a view request was in flight.
    gint64 unread;
    gint64 mentions;
    gint64 viewed_ms;
} mm_job_t;

/* A message whose files are being sent */
typedef struct
{
    channel_t *channel;
    post_t *post;
    GPtrArray *files;  // post_file_t
    GPtrArray *ids;    // of those on the server
    gint64 schedule_at; // to be sent later by the server, then; 0 for now
} mm_upload_t;

/* Files have a lane of their own, for a long transfer not to hold the messages. */
typedef struct
{
    mm_upload_t *upload;  // NULL for a download
    char *file_id;
    char *path;
} mm_file_job_t;

/* A reaction the user put or took away, until the server answers */
typedef struct
{
    char *post_id;
    char *name;
    gboolean confirmed;  // whether the server has it
    gboolean wanted;     // whether the user does
    guint jobs;          // requests not answered
} mm_asked_t;

/* One who is typing */
typedef struct
{
    char *channel_id;
    char *root_id;  // NULL for the channel itself
    char *user_id;
    gint64 until;   // by the clock here
} mm_typing_t;

struct mm_session_t
{
    char *host;
    char *token_file;
    const http_curl_t *curl;
    http_worker_t *worker;
    ws_worker_t *ws;
    const char *ws_status;
    gboolean ws_online;
    guint ws_epoch; // Counts WebSocket connections.
    GQueue queue;
    mm_job_t *active;
    GQueue file_queue;
    mm_file_job_t *file_active;
    guint64 file_serial;
    char *downloaded;
    guint64 serial;
    GPtrArray *channels;
    GPtrArray *trace;
    GPtrArray *found;
    guint search;        // the last search
    guint search_left;   // its requests to be answered
    guint search_failed; // its requests that failed: what it found is not all
    GPtrArray *choices;  // mm_choice_t
    guint find;
    guint find_left;
    gboolean find_first; // The choices are those of the search before.
    GPtrArray *left;     // Channels left, which requests may still refer to.
    guint version;
    GHashTable *teams;
    GHashTable *users;      // the names of people by their IDs: "First L."
    GHashTable *full_names; // "First Last (email)"
    GHashTable *statuses;   // person_status_t by the ID
    gint64 statuses_at;     // when they were asked for, 0 for never
    gboolean statuses_answered; // the active request is done with
    guint own_told;         // events and answers of the own status, to know an old one
    guint presence_gen;     // a break of the connection makes what was on its way old
    GHashTable *asked_users; // asked for, of those who type
    GHashTable *bots;       // the IDs of those who are no people
    GPtrArray *typing;      // mm_typing_t
    char *typed_in;         // where the others were told last that the user types
    gint64 typed_at;
    gint64 ws_seq;
    GHashTable *team_names; // the IDs of the teams by their names in addresses
    char *last_team;        // of the last channel shown that has one
    gint64 commands_at;     // not to be asked for before, after a failure
    GHashTable *commands;   // of each team: GPtrArray of command_t, NULL while they are asked for
    mm_refused_t refused;
    gboolean scheduled_on;   // the server sends messages later
    GPtrArray *scheduled;    // scheduled_t by the time, NULL until they came
    guint scheduled_asked;   // the last time they were asked for
    guint scheduled_left;    // the teams whose answer did not come yet
    gboolean scheduled_partial; // the answer of one of them did not come: none is taken as gone
    gboolean scheduled_stale;   // to be asked for again once the server may be asked
    GHashTable *scheduled_seen; // the IDs that came in the answers this time, or in events meanwhile
    GHashTable *scheduled_gone; // the IDs taken away while the answers are on their way
    char *outsiders_of;     // "channel word" that outsiders are of, or are asked for
    GPtrArray *outsiders;   // member_t, NULL while they are asked for
    const char *go_to;
    GPtrArray *threads;     // thread_t
    gboolean threads_known; // whether it is known that the server has them
    gboolean threads_on;
    guint threads_asked;    // the last time they were asked for
    guint threads_teams;    // of which no last page came yet
    gboolean threads_whole; // all their pages came
    GHashTable *threads_touched;  // the IDs that changed since they were asked for
    GHashTable *threads_read;  // the time each was asked to be read until: gint64 by ID
    GHashTable *asked;      // mm_asked_t by "post name"
    char *me;
    char *me_handle;     // which mentions name
    GPtrArray *mention_words; // what mentions the user: @name and the words of the settings
    char *mention_first; // the first name, which mentions the user as it is written; NULL for none
    char *located[3];    // the channel, the message and the root of the last one located
    channel_t *selected;
    channel_t *kept_unread; // shown, and not seen until another one is
    GHashTable *saved;   // the IDs of the messages the user saved
    GPtrArray *emoji;    // the names of the custom emoji of the server, in the order they came
    GHashTable *emoji_known; // the same names, to find one at once
    GHashTable *emoji_round; // the names the pages asked for now have, and events since; NULL for none
    gboolean emoji_again;   // they are to be asked for once more after these
    guint saved_told;    // how many times the server told of saves by events
    GHashTable *saved_listed; // the IDs a list of the saved ones has so far
    char *thread_kept_unread; // the ID of the thread open marked unread, not read until opened again
    guint thread_unread_asked; // how many times a thread was marked unread: a job knows its turn
    gint64 retry_at;
    gboolean stopped;
    notify_t notify_rule;
    mm_notice_t notice;
    gboolean ready;
    const char *status;
    mm_event_fn notify;
    void *notify_data;
};

/* session.c */
gboolean mm_job_is_find (const mm_job_t *job);
void mm_status (mm_session_t *session, const char *status);
void mm_job_free (mm_job_t *job);
mm_job_t *mm_queue (mm_session_t *session, mm_operation_t operation, char *path, char *body, gboolean first);
char *mm_url_part (const char *value);
channel_t *mm_find_channel (const mm_session_t *session, const char *id);
void mm_clear_queue (mm_session_t *session);
gboolean mm_available (mm_session_t *session);
void mm_start_next (mm_session_t *session);
void mm_start_file (mm_session_t *session);

/* result.c */
gboolean mm_result (mm_session_t *session, const mm_job_t *job, JsonNode *root);

/* ws.c */
void mm_start_ws (mm_session_t *session);

/* channels.c */
void mm_queue_users (mm_session_t *session, GHashTable *ids);
void mm_remember_person (mm_session_t *session, const char *id, JsonObject *object);
gboolean mm_people (mm_session_t *session, JsonArray *array, gboolean teams);
void mm_refresh_names (mm_session_t *session);
void mm_add_channels (mm_session_t *session, const char *team_id, const char *team, GPtrArray *channels);
channel_t *mm_add_channel (mm_session_t *session, JsonObject *object);
void mm_drop_channel (mm_session_t *session, channel_t *channel);
/* The channel of @object, as the server has it after a change: its header */
void mm_channel_updated (mm_session_t *session, JsonObject *object);
void mm_fetch_channel (mm_session_t *session, const char *id, gboolean open, gboolean announce, const char *notice);
void mm_relist (mm_session_t *session, const char *team_id, const GPtrArray *channels);
void mm_choice_free (gpointer data);
gboolean mm_add_choices (mm_session_t *session, const mm_job_t *job, JsonArray *array);
gboolean mm_add_members (mm_session_t *session, const mm_job_t *job, JsonArray *array);
gboolean mm_outsiders_came (mm_session_t *session, const mm_job_t *job, JsonObject *object);

/* posts.c */
void mm_name_quote (mm_session_t *session, post_quote_t *quote, GHashTable *ids);
void mm_asked_free (gpointer asked);
void mm_react_done (mm_session_t *session, const mm_job_t *job, gboolean ok);
void mm_react (mm_session_t *session, JsonObject *root, JsonObject *data, gboolean added);
void mm_view (mm_session_t *session, channel_t *channel);
/* Read up to where the answer or the event of the server tells */
void mm_channel_unread_at (mm_session_t *session, channel_t *channel, JsonObject *object);
void mm_channel_seen (channel_t *channel);
void mm_sync_channel (mm_session_t *session, channel_t *channel);
void mm_add_posts (mm_session_t *session, const mm_job_t *job, GPtrArray *posts);
post_t *mm_find_post (channel_t *channel, const char *id, const char *pending_id);
void mm_insert_post (channel_t *channel, post_t *post);
void mm_set_post_time (channel_t *channel, post_t *post, gint64 time_ms);
gboolean mm_merge_post (mm_session_t *session, channel_t *channel, post_t *post, const char *edit_base);

/* search.c */
void mm_found_free (gpointer data);
void mm_add_found (mm_session_t *session, GPtrArray *posts);
/* What mentions the user, from the user as the server has it: @name, the words of the settings, the
   first name if it is one */
void mm_mention_words (mm_session_t *session, JsonObject *me);
/* The groups of the user asked for, the user had again: the mentions are looked for when they come */
void mm_mentions_groups (mm_session_t *session);
/* The groups of the user have come, NULL for none: the mentions are looked for. */
void mm_mentions_search (mm_session_t *session, JsonArray *groups);
#define MM_MENTIONS_PAGE 60  // messages a page of a search for mentions
#define MM_MENTIONS_PAGES 5  // at most, each word in each team
/* After a page of a search for mentions that found @found: the next page, if it may have more, or
   the search marked as not all at the last page asked for */
void mm_mentions_next (mm_session_t *session, const mm_job_t *job, guint found);
/* What a search for mentions found that does not mention the user, or is the user's, goes. */
void mm_mentions_only (const mm_session_t *session, const mm_job_t *job, GPtrArray *posts);

/* status.c */
gboolean mm_statuses_list (mm_session_t *session, const mm_job_t *job, JsonArray *array);
gboolean mm_status_set (mm_session_t *session, const mm_job_t *job, JsonObject *object);
void mm_presence_lost (mm_session_t *session);
GPtrArray *mm_typing_new (void);
gboolean mm_typing_over (mm_session_t *session, const char *channel_id, const char *root_id, const char *user_id);
gboolean mm_ws_presence (mm_session_t *session, const char *event, JsonObject *root, JsonObject *data);
void mm_typed (mm_session_t *session);

/* scheduled.c */
void mm_scheduled_config (mm_session_t *session, JsonObject *config);
void mm_scheduled_load (mm_session_t *session);
gboolean mm_scheduled_list (mm_session_t *session, const mm_job_t *job, JsonObject *object);
gboolean mm_scheduled_done (mm_session_t *session, const mm_job_t *job, JsonObject *object);
void mm_scheduled_failed (mm_session_t *session, const mm_job_t *job);
/* One sent now in place of later goes from the server */
void mm_scheduled_sent (mm_session_t *session, const char *id);
gboolean mm_ws_scheduled (mm_session_t *session, const char *event, JsonObject *data);
char *mm_scheduled_body (const char *id, const char *channel_id, const char *root_id, const char *message,
                         const GPtrArray *file_ids, gint64 at_ms);

/* commands.c */
gboolean mm_commands_list (mm_session_t *session, const mm_job_t *job, JsonArray *array);
gboolean mm_command_done (mm_session_t *session, const mm_job_t *job, JsonObject *object);
void mm_command_failed (mm_session_t *session, const mm_job_t *job, gboolean unknown);
gboolean mm_ws_ephemeral (mm_session_t *session, const char *event, JsonObject *data);
gboolean mm_job_is_late (const mm_job_t *job);
void mm_commands_failed (mm_session_t *session, const mm_job_t *job);

/* threads.c */
gboolean mm_threads_config (mm_session_t *session, JsonObject *object);
gboolean mm_threads_list (mm_session_t *session, const mm_job_t *job, JsonObject *object);
void mm_thread_was_read (mm_session_t *session, const mm_job_t *job, JsonObject *object);
/* emoji.c */
#define MM_EMOJI_PAGE 200   // custom emoji a page
#define MM_EMOJI_PAGES 50   // pages of them at most
void mm_load_emoji (mm_session_t *session);
void mm_emoji_page (mm_session_t *session, const mm_job_t *job, JsonArray *array);
void mm_emoji_added (mm_session_t *session, JsonObject *emoji);
void mm_emoji_done (mm_session_t *session, gboolean whole);
/* saved.c */
void mm_saved_preferences (mm_session_t *session, JsonArray *preferences, gboolean add);
void mm_saved_told (mm_session_t *session, JsonArray *preferences, gboolean add);
void mm_saved_list (mm_session_t *session, const mm_job_t *job, JsonArray *preferences);
gboolean mm_pin_or_save_told (mm_session_t *session, const char *id, gboolean save, gboolean state);
void mm_load_saved (mm_session_t *session);
void mm_post_saved (const mm_session_t *session, post_t *post);
void mm_pin_or_save_failed (mm_session_t *session, const mm_job_t *job);
void mm_pin_or_save_done (mm_session_t *session, const mm_job_t *job);
#define MM_SAVED_PAGE 60   // saved messages a page
#define MM_SAVED_PAGES 10  // pages of them at most
void mm_list_next (mm_session_t *session, const mm_job_t *job, guint found);
void mm_saved_found (mm_session_t *session, const GPtrArray *posts);
gboolean mm_list_restarted (mm_session_t *session, const mm_job_t *job);
void mm_saved_whole (mm_session_t *session);
void mm_pinned_whole (mm_session_t *session, const mm_job_t *job, const GPtrArray *posts);
/* Those of a channel, or the one of a message, are gone; NULL for none */
void mm_forget_threads (mm_session_t *session, const char *channel_id, const char *post_id);
gboolean mm_ws_thread (mm_session_t *session, const char *event, JsonObject *root, JsonObject *data);

/* notify.c */
char *mm_post_notice (const mm_session_t *session, const channel_t *channel, const post_t *post);
void mm_tell (mm_session_t *session, channel_t *channel, const char *body, const char *post_id, const char *root_id);

#endif

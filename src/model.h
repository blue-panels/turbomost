/* turbomost: chat data shared by the UI and REST client. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_MODEL_H
#define TURBOMOST_MODEL_H

#include "lib/global.h"

typedef enum
{
    POST_DELIVERED,
    POST_PENDING,
    POST_FAILED,
} post_delivery_t;

typedef struct
{
    char *id;      // NULL until it is on the server
    char *name;
    gint64 size;
    GBytes *data;  // of a file to be sent
} post_file_t;

/* A message a link of it shows: Mattermost puts it in the one with the link. */
typedef struct
{
    char *user_id;
    char *author;   // the name, the ID until it is known
    gint64 time_ms;
    gboolean named;  // by a webhook, which took this name
    char *text;
    char *channel;  // where it is, NULL if not known
} post_quote_t;

/* One reaction of one person */
typedef struct
{
    char *name;     // of the emoji, as Mattermost calls it: "+1", "smile"
    char *user_id;
    gboolean own;   // of the user of this program
} post_reaction_t;

/* What a bot or a webhook shows under its message, or in place of it; NULL for what is not there */
typedef struct
{
    char *color;    // of its bar: #RRGGBB, or good, warning and danger
    char *pretext;  // Markdown over it
    char *title;
    char *link;     // of the title
    char *text;     // Markdown, the fields after it
    char *footer;
    gboolean preview;  // of a link in the message, as the server found the page: no part of its text,
                       // and its text is plain
    char *site;     // the name of the site previewed, NULL for none
} post_attachment_t;

typedef struct
{
    char *id;
    char *user_id;
    char *channel_id;
    char *pending_id;
    char *root_id;
    guint reply_count;
    gint64 update_ms;
    gint64 edit_ms;
    gboolean deleted;
    gint64 time_ms;
    char *author;
    gboolean webhook;  // sent by a webhook of the user
    gboolean named;    // the author is the name the webhook took, not the one of the user
    gboolean bot;
    gboolean pinned;   // to its channel
    gboolean saved;    // by the user
    gboolean ephemeral;  // for the user alone, the server does not keep it
    char *text;
    GPtrArray *attachments;  // post_attachment_t, NULL for none
    GPtrArray *files;  // post_file_t, NULL for none
    post_quote_t *quote;   // NULL for none
    GPtrArray *reactions;  // post_reaction_t in the order they came, NULL for none
    post_delivery_t delivery;
} post_t;

post_file_t *post_file_new (const char *id, const char *name, gint64 size);
void post_file_free (gpointer file);

void post_quote_free (post_quote_t *quote);
post_reaction_t *post_reaction_new (const char *name, const char *user_id);
void post_reaction_free (gpointer reaction);

void post_attachment_free (gpointer attachment);

/* The name of the user a post is of; the one a webhook took stays. FALSE if nothing changed */
gboolean post_set_author (post_t *post, const char *name);
/* Add or take away the reaction of a person. FALSE if it is so already */
gboolean post_react (post_t *post, const char *name, const char *user_id, gboolean own, gboolean added);
/* Whether the user of this program has reacted so */
gboolean post_has_own_reaction (const post_t *post, const char *name);
/* All that a post says: its text and that of the attachments */
char *post_whole_text (const post_t *post);

post_t *post_new (gint64 time_ms, const char *author, const char *text);
void post_free (gpointer post);

/* A slash command of a server */
typedef struct
{
    char *trigger;  // without the slash
    char *about;
    char *hint;     // of its arguments
} command_t;

void command_free (gpointer command);

/* A thread the user follows */
typedef struct
{
    char *id;            // of its first message
    char *team_id;       // NULL or "" for one of a direct message
    post_t *root;
    gint64 replies;
    gint64 last_reply_ms;
    gint64 viewed_ms;    // read up to here
    gint64 unread;       // replies not read
    gint64 mentions;     // of the user, in them
    GPtrArray *people;   // the IDs of those who wrote in it
    guint listed;        // the list it was in last, to know those that went
} thread_t;

thread_t *thread_new (const char *id);
void thread_free (gpointer thread);

/* Whether a person is here, in the order of a list */
typedef enum
{
    PERSON_UNKNOWN,
    PERSON_ONLINE,
    PERSON_AWAY,
    PERSON_DND,
    PERSON_OFFLINE,
    PERSON_STATUSES,
} person_status_t;

/* A person in a channel */
typedef struct
{
    person_status_t status;
    char *id;
    char *name;       // the handle
    char *full_name;  // first and last name and the nickname, "" for none
    char *display;    // "Имя Ф." as the feed names people, NULL for the handle
} member_t;

member_t *member_new (const char *id, const char *name, const char *full_name);
void member_free (gpointer member);

/* What to notify of in a channel */
typedef enum
{
    NOTIFY_DEFAULT, // as set for all channels
    NOTIFY_ALL,
    NOTIFY_MENTIONS,
    NOTIFY_NONE,
} notify_t;

typedef struct
{
    char *id;
    char *handle;
    char *team_id;
    char *team;
    guint members_from;  // the next member to be asked about, of a great many
    char *peer_id;
    char type;
    gint64 total_posts;
    gint64 last_post_ms; // of the newest message, which orders direct messages
    gint64 unread;
    gint64 mentions;
    gint64 viewed_ms;  // when the user saw the channel last; 0 if not known
    // All changes up to since_ms are cached. Live events advance it only if sync_epoch is current.
    gint64 since_ms;
    guint sync_epoch;
    char *name;
    char *title;     // over the messages, NULL for the name: the full name of the person
    char *header;    // what the channel is about now, as its members wrote; NULL for none
    char *draft;
    GPtrArray *posts;
    char *oldest_id; // Where the next page of history ends.
    gboolean loaded;
    guint pins_told;  // how many times a copy of one of its messages told of a pin
    gboolean loading;
    gboolean older;
    notify_t notify;
    char *sound;     // of its notifications, as in sound.h; NULL for that of all
    gboolean gone;   // The user is not in the channel any more.
    GPtrArray *members; // member_t by name, NULL until asked for; never changed, only replaced
} channel_t;

/* A message to be sent later, by the server or, where it cannot, by this program */
typedef struct
{
    char *id;
    char *channel_id;
    char *root_id;   // the thread it goes to, NULL for none
    char *message;
    GPtrArray *file_ids;  // of the files on the server, NULL for none
    gint64 at_ms;    // when, in the time of the server
    gint64 update_ms;
    char *error;     // why it was not sent, NULL for none
    gboolean local;  // kept here: the server has none
    char *host;      // of the server, of one kept here
    GPtrArray *paths; // the copies of its files, of one kept here; NULL for none
    gboolean sending; // of one kept here: taken to be sent
    int tries;        // of one kept here: the times it could not go for a while, as with no connection
} scheduled_t;

scheduled_t *scheduled_new (void);
void scheduled_free (gpointer scheduled);

channel_t *channel_new (const char *name);
void channel_free (gpointer channel);
/* The replies go with the post that starts a thread. */
void channel_delete_post (channel_t *channel, post_t *post);
char *model_label (const char *text);

#endif

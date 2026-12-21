/* turbomost: what the files of turbomost ctl share. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_CTL_PRIVATE_H
#define TURBOMOST_CTL_PRIVATE_H

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <glib/gstdio.h>

#include "lib/global.h"
#include "lib/mcconfig.h"
#include "lib/tty/key.h"

#include "src/attachment.h"
#include "src/ctl.h"
#include "src/drafts.h"
#include "src/headless.h"
#include "src/mm/api.h"
#include "src/mm/json.h"
#include "src/net/http-body.h"
#include "src/net/ws-worker.h"
#include "src/scheduled-queue.h"
#include "src/servers.h"

/*** typedefs(not structures) and defined constants ****************************************/

/* Where a command reads or writes */
typedef struct
{
    char *host;
    char *token;
    char *channel_id;
    char *root_id;  // of the thread, NULL for the channel
    char *post_id;  // of the message a link leads to, NULL for another target
    char *title;    // "~it-office", "@anna"
} ctl_target_t;

/* What the commands of all servers, as mentions and unread, need of one server */
typedef struct
{
    ctl_target_t target;
    char *base;
    char *me;
    GHashTable *names;    // of the channels
    GHashTable *threads;  // root -> GPtrArray of its posts, NULL for one not read
    GHashTable *people;
    JsonParser *user;     // /users/me
    JsonParser *teams;    // /users/me/teams
} ctl_server_t;

/* A message found on a server, by mentions or search */
typedef struct
{
    post_t *post;
    ctl_server_t *server;
} ctl_found_t;

/* A channel or a thread with something not read, or a thread followed */
typedef struct
{
    char *server;
    char *name;
    char *channel_id;
    char *link;
    gint64 unread, mentions, last_ms;
    gint64 replies;  // of a thread
    gboolean muted;
    char *text;  // of the first message of a thread, NULL for a channel
    char *author_id;  // of the first message of a thread
    char *author;
} ctl_unread_t;

/*** declarations of the functions and variables more than one file uses ***********************/

extern headless_t *ctl_headless;
void ctl_target_free (ctl_target_t *target);
int ctl_fail (const char *format, ...) G_GNUC_PRINTF (1, 2);
void ctl_print_to (FILE *out, const char *format, ...) G_GNUC_PRINTF (2, 3);
void ctl_print (const char *format, ...) G_GNUC_PRINTF (1, 2);
JsonParser *ctl_call (const ctl_target_t *target, const char *method, const char *path, const char *body);
JsonObject *ctl_object (JsonParser *parser);
JsonArray *ctl_array (JsonParser *parser);
char *ctl_link_base (const char *host);
char *ctl_server (const char *asked);
gboolean ctl_resolve (const char *text, const char *server, const char *team, ctl_target_t *target);
char *ctl_channel_title (const ctl_target_t *target, JsonObject *channel);
GHashTable *ctl_people (const ctl_target_t *target, const GPtrArray *posts);
char *ctl_size (gint64 size);
char *ctl_time (gint64 ms);
int ctl_read (const ctl_target_t *target, const char *text, const char *server, const char *team, int limit,
              gboolean files, gboolean json);
char *ctl_text (const char *given);
GPtrArray *ctl_read_files (char **paths);
int ctl_draft (const ctl_target_t *target, char **paths, const char *given);
GPtrArray *ctl_upload (const ctl_target_t *target, const GPtrArray *files);
int ctl_schedule (const ctl_target_t *target, const char *when, char **paths, const char *given);
const char *ctl_channel_name (const ctl_target_t *target, GHashTable *names, const char *id);
int ctl_scheduled (const char *server, gboolean json);
char *ctl_me (const ctl_target_t *target);
int ctl_react (const ctl_target_t *target, const char *emoji, gboolean remove);
int ctl_send (const ctl_target_t *target, char **paths, const char *given, gboolean yes);
int ctl_edit (const ctl_target_t *target, const char *given);
int ctl_command (const ctl_target_t *target, const char *text, gboolean yes);
GPtrArray *ctl_servers_open (const char *server, int *failed);
int ctl_mentions (const char *server, gint64 since_ms, int limit, gboolean json);
int ctl_search (const char *terms, const char *server, gint64 since_ms, int limit, gboolean json);
int ctl_pinned (const ctl_target_t *target, int limit, gboolean json);
int ctl_saved (const char *server, int limit, gboolean json);
int ctl_pin (const ctl_target_t *target, gboolean remove);
int ctl_save (const ctl_target_t *target, gboolean remove);
JsonParser *ctl_call_optional (const ctl_target_t *target, const char *path, gboolean *failed);
void ctl_unread_free (gpointer data);
int ctl_unread (const char *server, gboolean json);
int ctl_threads (const char *server, gboolean unread_only, int limit, gboolean json);
int ctl_mark_read (const ctl_target_t *target);
int ctl_who (const char *who, const char *server, gboolean json);
int ctl_status (const char *state, const char *custom, const char *emoji, gint64 until_ms, gboolean clear,
                const char *server);
int ctl_watch (const char *server, gboolean mentions_only, gint64 until_ms, gboolean json);
int ctl_change_scheduled (const char *id, const char *server, const char *when, const char *given, gboolean remove);

#endif

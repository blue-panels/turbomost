/* turbomost: asynchronous Mattermost REST session. GPL-3.0-or-later, see COPYING. */

#ifndef TURBOMOST_MM_SESSION_H
#define TURBOMOST_MM_SESSION_H

#include "model.h"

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
    MM_FOUND,
    MM_FILE,
    MM_POST,
} mm_event_t;

typedef struct
{
    channel_t *channel;
    post_t *post;
} mm_found_t;

// Called by the UI thread through the HTTP worker's select channel.
typedef void (*mm_event_fn) (mm_event_t event, channel_t *channel, void *data);

mm_session_t *mm_session_new (const char *host, const char *token_file, const char *cache_dir,
                              mm_event_fn notify, void *data, GError **error);
void mm_session_free (mm_session_t *session);

const GPtrArray *mm_session_channels (const mm_session_t *session);
const GPtrArray *mm_session_trace (const mm_session_t *session);
const char *mm_session_status (const mm_session_t *session);
/* Whether new messages come */
gboolean mm_session_online (const mm_session_t *session);
/* Search all teams. Empty terms drop what was found. MM_FOUND tells of the results. */
void mm_session_search (mm_session_t *session, const char *terms);
/* mm_found_t, the newest first; busy while more may come */
const GPtrArray *mm_session_found (const mm_session_t *session, gboolean *busy);
void mm_session_set_notifications (mm_session_t *session, gboolean enable);
void mm_session_resume (mm_session_t *session);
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
gboolean mm_session_delete (mm_session_t *session, channel_t *channel, const char *post_id);
gboolean mm_session_send (mm_session_t *session, channel_t *channel, const char *message,
                          const char *root_id);

#endif

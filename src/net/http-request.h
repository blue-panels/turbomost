/** \file http-request.h
 *  \brief Header: a request of the http plugin and its response
 */

#ifndef MC__HTTP_REQUEST_H
#define MC__HTTP_REQUEST_H

#include "lib/global.h"

#include "http-body.h"
#include "http-curl.h"

/*** typedefs(not structures) and defined constants **********************************************/

/* The defaults of a request and their hard limits */
#define HTTP_TIMEOUT_MS         30000
#define HTTP_TIMEOUT_MAX_MS     (10 * 60 * 1000)
#define HTTP_CONNECT_TIMEOUT_MS 5000
#define HTTP_RESPONSE_BYTES     (16 * 1024 * 1024)
#define HTTP_RESPONSE_MAX_BYTES (64 * 1024 * 1024)
#define HTTP_REQUEST_BODY_MAX   (16 * 1024 * 1024)
#define HTTP_URL_MAX            (64 * 1024)
#define HTTP_METHOD_MAX         32
#define HTTP_HEADERS_MAX        256
#define HTTP_HEADER_BYTES_MAX   (256 * 1024)

/*** enums ***************************************************************************************/

/* How a request ended */
typedef enum
{
    HTTP_STATE_PENDING = 0,  // not yet
    HTTP_STATE_COMPLETE,     // a response came, whatever its status
    HTTP_STATE_ERROR,        // no response, or not the whole of it
    HTTP_STATE_CANCELLED
} http_state_t;

/*** structures declarations (and typedefs of structures)*****************************************/

typedef struct
{
    char *name;
    char *value;
} http_header_t;

/* The cookies of a session: the requests that ask for them share them, as a browser would,
   each cookie with the site that set it.  Freed by whichever thread lets the last go. */
typedef struct
{
    const http_curl_t *curl;
    CURLSH *share;
    gint refs;  // atomic
} http_jar_t;

/* A request as start takes it, checked, its own copy of everything */
typedef struct
{
    char *method;
    char *url;
    GPtrArray *headers;  // http_header_t
    GBytes *body;        // NULL: none
    long timeout_ms;
    long connect_timeout_ms;
    gsize max_response_bytes;
    long http_version;  // HTTP_CURL_HTTP_VERSION_*
    gboolean follow;    // follow the redirects the rules allow
    int max_redirects;
    gboolean cookies;    // the cookies of the session: the caller gives the jar
    http_jar_t *jar;     // NULL: no cookies
    unsigned long auth;  // HTTP_CURLAUTH_*, 0 for none: libcurl answers the challenge
    char *user;
    char *password;
} http_request_t;

/* A hop of a request that was redirected */
typedef struct
{
    char *method;
    char *url;  // as a trace shows it
    long status;
} http_hop_t;

/* What came back */
typedef struct
{
    http_state_t state;
    const char *error_kind;  // static: "dns", "connect", "tls", "timeout", "io", "limit"...
    char *error;             // the message, safe for a terminal, NULL for none
    long status;
    long http_version;    // 10, 11, 20, 30; 0 when unknown
    GPtrArray *headers;   // http_header_t, of the last response (no 1xx)
    GPtrArray *trailers;  // http_header_t, after the body
    gboolean head_done;   // the empty line after the head has come
    gsize header_bytes;
    http_body_t *body;
    double total_ms;
    GPtrArray *trace;  // http_hop_t, the redirects followed
    char *url;         // the last URL, as a trace shows it
} http_response_t;

/*** global variables defined in .c file *********************************************************/

/*** declarations of public functions ************************************************************/

/* The request of the arguments of start, a{sv}; NULL with @error when they are not right.  The
   keys @skip names (NULL ended) belong to the caller. */
http_request_t *http_request_new (GVariant *args, const char *const *skip, GError **error);
void http_request_free (http_request_t *request);

/* The jar of a session, NULL when libcurl has none */
http_jar_t *http_jar_new (const http_curl_t *curl);
http_jar_t *http_jar_ref (http_jar_t *jar);
void http_jar_unref (http_jar_t *jar);

/* Whether @name is a token of HTTP, as a method and the name of a header are */
gboolean http_token_valid (const char *name, gsize max);
/* Whether @url is an absolute http or https URL without user info nor bytes of control */
gboolean http_url_valid (const char *url);

http_response_t *http_response_new (http_body_kept_t *kept);
void http_response_free (http_response_t *response);
/* Forget the head and the body of a hop that is redirected; the trace stays */
void http_response_next_hop (http_response_t *response);
/* Add a line of the head of a response, CR LF at its end or not; a status line starts it
   again: the head of a 1xx goes away.  The lines after the empty one are trailers. */
void http_response_header_line (http_response_t *response, const char *line, gsize len);

/* The text of @text with what a terminal would act on put as \xNN: what of the network goes into
   a message */
char *http_text_clean (const char *text, gsize len);

/*** inline functions ****************************************************************************/

#endif

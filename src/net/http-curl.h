/** \file http-curl.h
 *  \brief Header: libcurl, loaded at run time as libpq is by the query plugin
 *
 * The plugin is not linked with libcurl: the editor loads every plugin when it starts, and libcurl
 * would bring its TLS and HTTP/2 libraries to every start.  What it needs of libcurl is declared
 * here, the values as curl.h of 7.68 and later has them; they do not change between versions.
 */

#ifndef MC__HTTP_CURL_H
#define MC__HTTP_CURL_H

#include <time.h>

#include "lib/global.h"

/*** typedefs(not structures) and defined constants **********************************************/

typedef void CURL;
typedef void CURLM;
typedef void CURLU;
typedef void CURLSH;
typedef int CURLcode;
typedef int CURLMcode;
typedef gint64 curl_off_t;

typedef size_t (*http_curl_write_fn) (char *ptr, size_t size, size_t nmemb, void *userdata);

/* The oldest libcurl: curl_multi_wakeup () came in 7.68.0 */
#define HTTP_CURL_MIN_VERSION 0x074400

#define HTTP_CURL_ERROR_SIZE  256

/* CURLoption */
#define HTTP_CURLOPT_WRITEDATA           10001
#define HTTP_CURLOPT_URL                 10002
#define HTTP_CURLOPT_PROXY               10004
#define HTTP_CURLOPT_ERRORBUFFER         10010
#define HTTP_CURLOPT_WRITEFUNCTION       20011
#define HTTP_CURLOPT_POSTFIELDS          10015
#define HTTP_CURLOPT_HTTPHEADER          10023
#define HTTP_CURLOPT_HEADERDATA          10029
#define HTTP_CURLOPT_CUSTOMREQUEST       10036
#define HTTP_CURLOPT_NOBODY              44
#define HTTP_CURLOPT_FOLLOWLOCATION      52
#define HTTP_CURLOPT_SSL_VERIFYPEER      64
#define HTTP_CURLOPT_HEADERFUNCTION      20079
#define HTTP_CURLOPT_HTTPGET             80
#define HTTP_CURLOPT_SSL_VERIFYHOST      81
#define HTTP_CURLOPT_HTTP_VERSION        84
#define HTTP_CURLOPT_NOSIGNAL            99
#define HTTP_CURLOPT_ACCEPT_ENCODING     10102
#define HTTP_CURLOPT_PRIVATE             10103
#define HTTP_CURLOPT_TIMEOUT_MS          155
#define HTTP_CURLOPT_CONNECTTIMEOUT_MS   156
#define HTTP_CURLOPT_CONNECT_ONLY        141
#define HTTP_CURLOPT_NOPROGRESS          43
#define HTTP_CURLOPT_XFERINFODATA        10057
#define HTTP_CURLOPT_XFERINFOFUNCTION   20219
#define HTTP_CURLOPT_PROTOCOLS_STR      10318
#define HTTP_CURLOPT_QUICK_EXIT          322
#define HTTP_CURLOPT_PROTOCOLS           181
#define HTTP_CURLOPT_REDIR_PROTOCOLS     182
#define HTTP_CURLOPT_COOKIEFILE          10031
#define HTTP_CURLOPT_SHARE               10100
#define HTTP_CURLOPT_HTTPAUTH            107
#define HTTP_CURLOPT_USERNAME            10173
#define HTTP_CURLOPT_PASSWORD            10174
#define HTTP_CURLOPT_POSTFIELDSIZE_LARGE 30120

/* CURLINFO */
#define HTTP_CURLINFO_REDIRECT_URL  0x10001f
#define HTTP_CURLINFO_PRIVATE       0x100015
#define HTTP_CURLINFO_RESPONSE_CODE 0x200002
#define HTTP_CURLINFO_HTTP_VERSION  0x20002e
#define HTTP_CURLINFO_TOTAL_TIME    0x300003
#define HTTP_CURLINFO_ACTIVESOCKET  0x50002c

/* CURLUPart and the flags of the URL API */
#define HTTP_CURLUPART_URL      0
#define HTTP_CURLUPART_SCHEME   1
#define HTTP_CURLUPART_USER     2
#define HTTP_CURLUPART_PASSWORD 3
#define HTTP_CURLUPART_HOST     5
#define HTTP_CURLUPART_PORT     6
#define HTTP_CURLUPART_PATH     7
#define HTTP_CURLUPART_QUERY    8
#define HTTP_CURLUPART_FRAGMENT 9
#define HTTP_CURLU_DEFAULT_PORT (1U << 0)
#define HTTP_CURLUE_OK          0

/* CURLAUTH, CURLSHoption, curl_lock_data */
#define HTTP_CURLAUTH_BASIC        1UL
#define HTTP_CURLAUTH_DIGEST       2UL
#define HTTP_CURLSHOPT_SHARE       1
#define HTTP_CURL_LOCK_DATA_COOKIE 2

/* CURLMoption */
#define HTTP_CURLMOPT_MAX_TOTAL_CONNECTIONS 13

#define HTTP_CURLMSG_DONE                   1

#define HTTP_CURLPROTO_HTTP                 1L
#define HTTP_CURLPROTO_HTTPS                2L

#define HTTP_CURL_HTTP_VERSION_NONE         0L
#define HTTP_CURL_HTTP_VERSION_1_0          1L
#define HTTP_CURL_HTTP_VERSION_1_1          2L
#define HTTP_CURL_HTTP_VERSION_2_0          3L

#define HTTP_CURL_GLOBAL_DEFAULT            3L

/* curl_version_info (): the age asked for, and the features */
#define HTTP_CURLVERSION_SIXTH      5
#define HTTP_CURL_VERSION_SSL       (1 << 2)
#define HTTP_CURL_VERSION_ASYNCHDNS (1 << 7)
#define HTTP_CURL_VERSION_HTTP2     (1 << 16)
#define HTTP_CURL_VERSION_HTTP3     (1 << 25)

/* CURLcode, those the plugin tells apart */
#define HTTP_CURLE_OK                       0
#define HTTP_CURLE_UNSUPPORTED_PROTOCOL     1
#define HTTP_CURLE_URL_MALFORMAT            3
#define HTTP_CURLE_COULDNT_RESOLVE_PROXY    5
#define HTTP_CURLE_COULDNT_RESOLVE_HOST     6
#define HTTP_CURLE_COULDNT_CONNECT          7
#define HTTP_CURLE_WRITE_ERROR              23
#define HTTP_CURLE_OPERATION_TIMEDOUT       28
#define HTTP_CURLE_SSL_CONNECT_ERROR        35
#define HTTP_CURLE_SSL_ENGINE_NOTFOUND      53
#define HTTP_CURLE_SSL_CERTPROBLEM          58
#define HTTP_CURLE_SSL_CIPHER               59
#define HTTP_CURLE_PEER_FAILED_VERIFICATION 60
#define HTTP_CURLE_USE_SSL_FAILED           64
#define HTTP_CURLE_SSL_CACERT_BADFILE       77
#define HTTP_CURLE_SSL_SHUTDOWN_FAILED      80
#define HTTP_CURLE_AGAIN                    81
#define HTTP_CURLE_SSL_CRL_BADFILE          82
#define HTTP_CURLE_SSL_ISSUER_ERROR         83
#define HTTP_CURLE_SSL_PINNEDPUBKEYNOTMATCH 90
#define HTTP_CURLE_SSL_INVALIDCERTSTATUS    91

/*** enums ***************************************************************************************/

/*** structures declarations (and typedefs of structures)*****************************************/

struct curl_slist;

#define HTTP_CURLWS_TEXT   (1U << 0)
#define HTTP_CURLWS_BINARY (1U << 1)
#define HTTP_CURLWS_CONT   (1U << 2)
#define HTTP_CURLWS_CLOSE  (1U << 3)
#define HTTP_CURLWS_PING   (1U << 4)

typedef struct
{
    int age, flags;
    curl_off_t offset, bytesleft;
    size_t len;
} http_curl_ws_frame_t;

/* CURLMsg */
typedef struct
{
    int msg;
    CURL *easy_handle;
    union
    {
        void *whatever;
        CURLcode result;
    } data;
} http_curl_msg_t;

/* The head of curl_version_info_data: the fields that every age has */
typedef struct
{
    int age;
    const char *version;
    unsigned int version_num;
    const char *host;
    int features;
    const char *ssl_version;
} http_curl_version_t;

/* The functions of libcurl */
typedef struct
{
    CURLcode (*curl_global_init) (long flags);
    time_t (*curl_getdate) (const char *date, const time_t *unused);
    const http_curl_version_t *(*curl_version_info) (int age);
    const char *(*curl_easy_strerror) (CURLcode code);

    CURL *(*curl_easy_init) (void);
    CURLcode (*curl_easy_setopt) (CURL *curl, int option, ...);
    CURLcode (*curl_easy_getinfo) (CURL *curl, int info, ...);
    CURLcode (*curl_easy_perform) (CURL *curl);
    void (*curl_easy_cleanup) (CURL *curl);
    CURLcode (*curl_ws_recv) (CURL *curl, void *buffer, size_t len, size_t *received,
                             const http_curl_ws_frame_t **frame);
    CURLcode (*curl_ws_send) (CURL *curl, const void *buffer, size_t len, size_t *sent,
                             curl_off_t frame_size, unsigned int flags);

    struct curl_slist *(*curl_slist_append) (struct curl_slist *list, const char *string);
    void (*curl_slist_free_all) (struct curl_slist *list);

    CURLM *(*curl_multi_init) (void);
    CURLMcode (*curl_multi_setopt) (CURLM *multi, int option, ...);
    CURLMcode (*curl_multi_add_handle) (CURLM *multi, CURL *curl);
    CURLMcode (*curl_multi_remove_handle) (CURLM *multi, CURL *curl);
    CURLMcode (*curl_multi_perform) (CURLM *multi, int *running);
    CURLMcode (*curl_multi_poll) (CURLM *multi, void *extra_fds, unsigned int extra_nfds,
                                  int timeout_ms, int *numfds);
    CURLMcode (*curl_multi_wakeup) (CURLM *multi);
    http_curl_msg_t *(*curl_multi_info_read) (CURLM *multi, int *msgs_in_queue);
    CURLMcode (*curl_multi_cleanup) (CURLM *multi);

    CURLU *(*curl_url) (void);
    void (*curl_url_cleanup) (CURLU *url);
    int (*curl_url_set) (CURLU *url, int part, const char *content, unsigned int flags);
    int (*curl_url_get) (const CURLU *url, int part, char **content, unsigned int flags);
    void (*curl_free) (void *p);

    CURLSH *(*curl_share_init) (void);
    int (*curl_share_setopt) (CURLSH *share, int option, ...);
    int (*curl_share_cleanup) (CURLSH *share);
} http_curl_t;

/*** global variables defined in .c file *********************************************************/

/*** declarations of public functions ************************************************************/

/* libcurl, loaded and initialized the first time; NULL with @error, which the caller frees, when
   it is not there, or too old */
const http_curl_t *http_curl_load (char **error);

/* The libcurl loaded, NULL when it is not */
const http_curl_version_t *http_curl_version (void);

/*** inline functions ****************************************************************************/

#endif

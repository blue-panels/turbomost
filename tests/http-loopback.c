/* Drive the real HTTP worker against the loopback fixture. */

#include <config.h>
#undef G_DISABLE_ASSERT

#include <poll.h>
#include <string.h>

#include "lib/tty/key.h"
#include "src/net/http-worker.h"

static int worker_fd = -1;
static select_fn dispatch;
static void *dispatch_data;
static GPtrArray *completed;

void
add_select_channel (int fd, select_fn callback, void *data)
{
    worker_fd = fd;
    dispatch = callback;
    dispatch_data = data;
}

void
delete_select_channel (int fd)
{
    g_assert_cmpint (fd, ==, worker_fd);
    worker_fd = -1;
    dispatch = NULL;
    dispatch_data = NULL;
}

static void
received (GPtrArray *done, void *data)
{
    (void) data;
    g_assert_null (completed);
    completed = done;
}

static void
exercise (http_worker_t *worker, const char *base, const char *path, int status)
{
    g_autofree char *url = g_strconcat (base, path, (char *) NULL);
    g_autoptr (GError) error = NULL;
    GVariantBuilder options;
    g_autoptr (GVariant) args = NULL;
    struct pollfd pfd = { worker_fd, POLLIN, 0 };
    http_request_t *request;
    http_done_t *result;

    g_variant_builder_init (&options, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add (&options, "{sv}", "url", g_variant_new_string (url));
    g_variant_builder_add (&options, "{sv}", "method", g_variant_new_string ("GET"));
    args = g_variant_ref_sink (g_variant_builder_end (&options));
    request = http_request_new (args, NULL, &error);
    g_assert_no_error (error);
    g_assert_nonnull (request);
    http_worker_start (worker, (guint64) status, request);
    g_assert_cmpint (poll (&pfd, 1, 5000), ==, 1);
    (void) dispatch (worker_fd, dispatch_data);
    g_assert_nonnull (completed);
    g_assert_cmpuint (completed->len, ==, 1);
    result = g_ptr_array_index (completed, 0);
    g_assert_cmpuint (result->id, ==, (guint64) status);
    g_assert_cmpint (result->response->state, ==, HTTP_STATE_COMPLETE);
    g_assert_cmpint (result->response->status, ==, status);
    g_assert_cmpuint (result->response->body->size, >, 0);
    g_clear_pointer (&completed, g_ptr_array_unref);
}

int
main (int argc, char **argv)
{
    g_autofree char *curl_error = NULL;
    g_autoptr (GError) error = NULL;
    const http_curl_t *curl;
    http_worker_t *worker;

    g_assert_cmpint (argc, ==, 2);
    g_assert_true (g_str_has_prefix (argv[1], "http://127.0.0.1:"));
    curl = http_curl_load (&curl_error);
    g_assert_nonnull (curl);
    worker = http_worker_new (curl, g_get_tmp_dir (), 1024 * 1024, received, NULL, &error);
    g_assert_no_error (error);
    g_assert_nonnull (worker);
    exercise (worker, argv[1], "/api/v4/users/me", 200);
    exercise (worker, argv[1], "/unauthorized", 401);
    exercise (worker, argv[1], "/rate-limited", 429);
    http_worker_free (worker);
    return 0;
}

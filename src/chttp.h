#pragma once
#if defined _WIN32 || defined __CYGWIN__
#ifdef BUILDING_CHTTP
#define CHTTP_PUBLIC __declspec(dllexport)
#else
#define CHTTP_PUBLIC __declspec(dllimport)
#endif
#elif defined __OS2__
#ifdef BUILDING_CHTTP
#define CHTTP_PUBLIC __declspec(dllexport)
#else
#define CHTTP_PUBLIC
#endif
#else
#ifdef BUILDING_CHTTP
#define CHTTP_PUBLIC __attribute__((visibility("default")))
#else
#define CHTTP_PUBLIC
#endif
#endif

#include <netinet/in.h>
#include <stddef.h>
#include <stdint.h>

#ifndef LISTEN_BACKLOG
#define LISTEN_BACKLOG 128
#endif

#ifndef BUF_READER_CAPACITY
#define BUF_READER_CAPACITY 8192
#endif
static_assert(BUF_READER_CAPACITY > 0);

#ifndef THRD_COUNT
#define THRD_COUNT 3
#endif
static_assert(THRD_COUNT > 0);

#ifndef JOBQ_CAPACITY
#define JOBQ_CAPACITY 10
#endif
static_assert(JOBQ_CAPACITY > 0);

typedef enum : uint8_t {
    http_success,
    http_err_invalid_argument,
    http_err_invalid_state,
    http_err_occupied_route,
    http_err_invalid_path,
    http_err_bind,
    http_err_listen,
    http_err_signal,
    http_err_write,
    http_err_unsupported_status,

    http_err_count,
} http_err_t;

CHTTP_PUBLIC const char *http_strerror(http_err_t err);

typedef struct path_t path_t;

typedef struct map_t map_t;

typedef enum http_method_t : uint8_t {
    http_get,
    http_post,
    http_put,
    http_patch,
    http_delete,

    http_method_count,
} http_method_t;

CHTTP_PUBLIC const char *http_method_str(http_method_t method);

typedef enum http_status_code_t {
    http_ok = 200,
    http_created = 201,
    http_accepted = 202,
    http_no_content = 204,
    http_moved_permanently = 301,
    http_found = 302,
    http_bad_request = 400,
    http_unauthorized = 401,
    http_forbidden = 403,
    http_not_found = 404,
    http_method_not_allowed = 405,
    http_conflict = 409,
    http_im_a_teapot = 418,
    http_internal_server_error = 500,
} http_status_code_t;

CHTTP_PUBLIC const char *http_status_str(http_status_code_t status);

typedef struct request_t {
    struct sockaddr_in addr;
    map_t *headers;
    map_t *query;
    path_t *path;
    http_method_t method;
} request_t;

typedef struct http_res_t http_res_t;

CHTTP_PUBLIC http_err_t http_res_status(http_res_t *res, uint16_t status);

CHTTP_PUBLIC http_err_t http_res_header(http_res_t *res, const char *name,
                                        const char *value);

CHTTP_PUBLIC http_err_t http_res_send(http_res_t *res, const void *data,
                                      size_t n);

CHTTP_PUBLIC http_err_t http_res_text(http_res_t *res, const char *s);

CHTTP_PUBLIC http_err_t http_res_end(http_res_t *res);

typedef void handler_t(request_t req, http_res_t *res, void *state);

typedef struct path_tree_t path_tree_t;

typedef struct {
    path_tree_t *handlers;
    void *state;
} http_server_t;

[[nodiscard]] CHTTP_PUBLIC http_server_t *
http_server_init(http_server_t *server, const void *state, size_t state_len);

CHTTP_PUBLIC void http_server_deinit(http_server_t *server);

CHTTP_PUBLIC http_err_t http_server_route(http_server_t *server,
                                          const char *path,
                                          http_method_t method,
                                          handler_t *handler);

[[nodiscard]] CHTTP_PUBLIC http_err_t http_server_listen(http_server_t *server,
                                                         const char *host,
                                                         const char *port);

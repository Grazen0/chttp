#include "http_server.h"
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <threads.h>
#include <unistd.h>

#define countof(ARR) (sizeof(ARR) / sizeof(*(ARR)))

#define PANIC(...)                                                          \
    do {                                                                    \
        __VA_OPT__(fprintf(stderr, "panic (%s:%d): ", __FILE__, __LINE__);) \
        __VA_OPT__(if (0))                                                  \
        fprintf(stderr, "panic (%s:%d)", __FILE__, __LINE__);               \
        __VA_OPT__(fprintf(stderr, __VA_ARGS__);)                           \
        fputc('\n', stderr);                                                \
        abort();                                                            \
    } while (0)

#define ASSERT(COND, ...) \
    if (!(COND))          \
    PANIC(__VA_ARGS__)

#define THRD_OK(EXPR) ASSERT((EXPR) == thrd_success)

#define HTTP_VERSION_STR "HTTP/1.1"
#define CRLF "\r\n"

static char *strdup_n(const char *src, size_t n)
{
    assert(src || n == 0);

    // using calloc already sets s[n] = '\0'
    char *s = calloc(n + 1, sizeof(*s));
    if (s)
        memcpy(s, src, n);
    return s;
}

static void *memdup(const void *src, size_t n)
{
    assert(src || n == 0);

    void *p = malloc(n);
    if (p)
        memcpy(p, src, n);
    return p;
}

[[nodiscard]] static int write_all(int fd, const void *buf, size_t n)
{
    const char *buf_chr = buf;

    while (n) {
        ssize_t len = write(fd, buf_chr, n);
        if (len == -1) {
            if (errno == EINTR)
                continue;

            return -1;
        }

        n -= len;
        buf_chr += len;
    }

    return 0;
}

[[nodiscard]] static char *vaprintf(const char fmt[static 1], va_list args)
{
    assert(fmt);

    va_list args_cpy;
    va_copy(args_cpy, args);
    int len = vsnprintf(nullptr, 0, fmt, args_cpy);
    va_end(args_cpy);

    if (len < 0)
        return nullptr;

    char *buf = malloc(len + 1);
    if (buf) {
        if (vsnprintf(buf, len + 1, fmt, args) < 0)
            goto err_cleanup;
    }

    return buf;

err_cleanup:
    free(buf);
    return nullptr;
}

[[nodiscard]] static char *aprintf(const char fmt[static 1], ...)
{
    assert(fmt);

    va_list args;
    va_start(args);
    char *retval = vaprintf(fmt, args);
    va_end(args);

    return retval;
}

[[nodiscard]] static int write_all_vfmt(int fd, const char fmt[static 1],
                                        va_list args)
{
    assert(fmt);
    assert(fd >= 0);

    char *s = vaprintf(fmt, args);
    if (!s)
        return -1;

    return write_all(fd, s, strlen(s));
}

[[nodiscard, nodiscard]] static int write_all_fmt(int fd,
                                                  const char fmt[static 1], ...)
{
    assert(fmt);
    assert(fd >= 0);

    va_list args = {};
    va_start(args);
    int retval = write_all_vfmt(fd, fmt, args);
    va_end(args);

    return retval;
}

typedef struct {
    uint8_t *buf;
    size_t len;
    size_t pos;
    int fd;
} buf_reader_t;

[[nodiscard]] static buf_reader_t *brd_init(int fd, buf_reader_t *brd)
{
    if (brd) {
        *brd = (buf_reader_t){};

        brd->buf = calloc(BUF_READER_CAPACITY, sizeof(*brd->buf));
        if (!brd->buf)
            return nullptr;

        brd->fd = fd;
    }

    return brd;
}

static void brd_deinit(buf_reader_t *brd)
{
    if (!brd)
        return;

    free(brd->buf);
    *brd = (buf_reader_t){};
}

static inline void brd_assert_valid(buf_reader_t brd)
{
    assert(brd.buf);
    assert(brd.pos <= brd.len);
    assert(brd.len <= BUF_READER_CAPACITY);
    assert(brd.fd != -1);
}

static inline void brd_assert_valid_ptr(const buf_reader_t *brd)
{
    assert(brd);
    brd_assert_valid(*brd);
}

static int brd_peek(buf_reader_t brd[static 1])
{
    brd_assert_valid_ptr(brd);

    if (brd->pos == brd->len) {
        ssize_t read_len = read(brd->fd, brd->buf, BUF_READER_CAPACITY);
        if (read_len == -1)
            return -1;

        if (read_len == 0)
            return EOF;

        brd->pos = 0;
        brd->len = read_len;
    }

    return brd->buf[brd->pos];
}

static int brd_read(buf_reader_t brd[static 1])
{
    brd_assert_valid_ptr(brd);
    int c = brd_peek(brd);
    ++brd->pos;
    return c;
}

typedef struct {
    int client_sfd;
} job_t;

typedef struct {
    job_t jobs[JOBQ_CAPACITY];
    size_t tail;
    size_t head;
} job_queue_t;

static inline void jobq_assert_valid(job_queue_t jobq)
{
    assert(jobq.tail < JOBQ_CAPACITY);
    assert(jobq.head < JOBQ_CAPACITY);
}

static inline void jobq_assert_valid_ptr(job_queue_t *jobq)
{
    assert(jobq);
    jobq_assert_valid(*jobq);
}

[[nodiscard]] static job_queue_t *jobq_init(job_queue_t *jobq)
{
    if (jobq)
        *jobq = (job_queue_t){};

    return jobq;
}

[[nodiscard]] static inline bool jobq_empty(const job_queue_t jobq[static 1])
{
    return jobq->head == jobq->tail;
}

[[nodiscard]] static inline bool jobq_full(const job_queue_t jobq[static 1])
{
    return (jobq->tail + 1) % JOBQ_CAPACITY == jobq->head;
}

static void jobq_push(job_queue_t jobq[static 1], job_t job)
{
    jobq_assert_valid_ptr(jobq);
    assert(!jobq_full(jobq));

    jobq->jobs[jobq->tail] = job;
    jobq->tail = (jobq->tail + 1) % JOBQ_CAPACITY;
}

static job_t jobq_pop(job_queue_t jobq[static 1])
{
    jobq_assert_valid_ptr(jobq);
    assert(!jobq_empty(jobq));

    job_t job = jobq->jobs[jobq->head];
    jobq->head = (jobq->head + 1) % JOBQ_CAPACITY;

    return job;
}

typedef struct {
    mtx_t mtx;
    cnd_t cnd;
    job_queue_t queue;
    bool tx_alive;
} job_channel_t;

[[nodiscard]] static job_channel_t *jchn_init(job_channel_t *jchn)
{
    if (jchn) {
        if (!jobq_init(&jchn->queue))
            goto err_cleanup_1;

        if (mtx_init(&jchn->mtx, mtx_plain) != thrd_success)
            goto err_cleanup_1;

        if (cnd_init(&jchn->cnd) != thrd_success)
            goto err_cleanup_2;

        jchn->tx_alive = true;
    }

    return jchn;

err_cleanup_2:
    mtx_destroy(&jchn->mtx);
err_cleanup_1:
    return nullptr;
}

static void jchn_kill_tx(job_channel_t *jchn)
{
    assert(jchn);

    THRD_OK(mtx_lock(&jchn->mtx));
    jchn->tx_alive = false;
    THRD_OK(cnd_broadcast(&jchn->cnd));
    THRD_OK(mtx_unlock(&jchn->mtx));
}

static void jchn_deinit(job_channel_t *jchn)
{
    if (jchn) {
        cnd_destroy(&jchn->cnd);
        mtx_destroy(&jchn->mtx);
    }
}

static int jchn_recv(job_channel_t jchn[static 1], job_t *out_job)
{
    assert(jchn);
    THRD_OK(mtx_lock(&jchn->mtx));

    int retval = 0;

    while (jchn->tx_alive && jobq_empty(&jchn->queue))
        THRD_OK(cnd_wait(&jchn->cnd, &jchn->mtx));

    if (!jchn->tx_alive && jobq_empty(&jchn->queue)) {
        retval = -1;
        goto cleanup;
    }

    job_t job = jobq_pop(&jchn->queue);
    if (out_job)
        *out_job = job;

cleanup:
    THRD_OK(mtx_unlock(&jchn->mtx));
    return retval;
}

static void jchn_send(job_channel_t jchn[static 1], job_t job)
{
    assert(jchn);
    ASSERT(jchn->tx_alive);

    THRD_OK(mtx_lock(&jchn->mtx));

    if (jobq_full(&jchn->queue)) {
        // TODO: handle full queue
    }

    jobq_push(&jchn->queue, job);
    THRD_OK(cnd_signal(&jchn->cnd));
    THRD_OK(mtx_unlock(&jchn->mtx));
}

typedef struct {
    size_t thrd_id;
    job_channel_t *job_chn;
} worker_ctx_t;

static void wctx_assert_valid_ptr(worker_ctx_t *wctx)
{
    assert(wctx);
    assert(wctx->job_chn);
}

static int worker_thread(void *ptr)
{
    worker_ctx_t *ctx = ptr;
    wctx_assert_valid_ptr(ctx);

    job_t job = {};
    while (jchn_recv(ctx->job_chn, &job) != -1) {
        printf("(%zu) job: %d\n", ctx->thrd_id, job.client_sfd);
        close(job.client_sfd);
    }

    fputs("finish thread ", stdout);
    putchar('0' + (int)ctx->thrd_id);
    putchar('\n');
    return 0;
}

static inline bool method_is_valid(http_method_t method)
{
    return method < http_method_count;
}

struct map_t {
    map_t *next;
    char *name;
    char *value;
};

static map_t *map_init(map_t *map, const char name[static 1],
                       const char value[1])
{
    if (map) {
        map->name = strdup(name);
        if (!map->name)
            goto err_cleanup_1;

        map->value = strdup(value);
        if (!map->value)
            goto err_cleanup_2;
    }

    return map;

err_cleanup_2:
    free(map->name);
err_cleanup_1:
    return nullptr;
}

static map_t *map_create(const char name[static 1], const char value[1])
{
    return map_init(calloc(1, sizeof(map_t)), name, value);
}

static void map_destroy(map_t *map);

static void map_deinit(map_t *map)
{
    if (map) {
        free(map->name);
        free(map->value);
        map_destroy(map->next);
    }
}

static void map_destroy(map_t *map)
{
    map_deinit(map);
    free(map);
}

static void map_prepend(map_t **map, const char name[static 1],
                        const char value[static 1])
{
    assert(map);
    assert(name);
    assert(value);

    map_t *new_head = map_create(name, value);
    ASSERT(new_head);

    new_head->next = *map;
    *map = new_head;
}

const char *http_status_str(http_status_code_t status)
{
    switch (status) {
        case http_ok:
            return "OK";
        case http_created:
            return "Created";
        case http_accepted:
            return "Accepted";
        case http_no_content:
            return "No Content";
        case http_moved_permanently:
            return "Moved Permanently";
        case http_found:
            return "Found";
        case http_bad_request:
            return "Bad Request";
        case http_unauthorized:
            return "Unauthorized";
        case http_forbidden:
            return "Forbidden";
        case http_not_found:
            return "Not Found";
        case http_method_not_allowed:
            return "Method Not Allowed";
        case http_conflict:
            return "Conflict";
        case http_im_a_teapot:
            return "I'm a teapot";
        case http_internal_server_error:
            return "Internal Server Error";
    }

    return nullptr;
}

const char *http_method_str(http_method_t method)
{
    if (method >= http_method_count)
        return nullptr;

    static const char *NAMES[http_method_count] = {
        [http_get] = "GET",     [http_post] = "POST",     [http_put] = "PUT",
        [http_patch] = "PATCH", [http_delete] = "DELETE",
    };

    return NAMES[method];
}

const char *http_strerror(http_err_t err)
{
    if (err >= http_err_count)
        return nullptr;

    static const char *NAMES[http_err_count] = {
        [http_success] = "Ok",
        [http_err_invalid_argument] = "Invalid argument",
        [http_err_invalid_state] = "Invalid state",
        [http_err_occupied_route] = "Route-method combo already has a handler",
        [http_err_invalid_path] = "Invalid path",
        [http_err_bind] = "Could not bind server",
        [http_err_listen] = "Could not start listening",
        [http_err_signal] = "Could not set signal handler",
        [http_err_write] = "Error writing to socket",
        [http_err_unsupported_status] = "Unsupported HTTP status code",
    };

    return NAMES[err];
}

typedef enum : uint8_t {
    ress_status,
    ress_headers,
    ress_body,
    ress_closed,

    ress_count,
} response_state_t;

struct http_res_t {
    map_t *headers;
    uint16_t status;
    int sfd;
    response_state_t state;
};

static void res_deinit(http_res_t *res)
{
    if (res) {
        *res = (http_res_t){};
        map_destroy(res->headers);
    }
}

static inline void res_assert_valid(http_res_t res)
{
    assert(res.state < ress_count);
}

static inline void res_assert_valid_ptr(const http_res_t *res)
{
    assert(res);
    res_assert_valid(*res);
}

http_err_t http_res_status(http_res_t *res, uint16_t status)
{
    if (!res)
        return http_err_invalid_argument;

    res_assert_valid(*res);

    if (!http_status_str(status))
        return http_err_unsupported_status;

    res->status = status;
    return http_success;
}

#define TRANSFER_ENCODING "Transfer-Encoding"

http_err_t http_res_header(http_res_t *res, const char *name, const char *value)
{
    if (!res)
        return http_err_invalid_argument;

    res_assert_valid(*res);

    if (!name || !value)
        return http_err_invalid_argument;

    // TODO: handle special headers in a better way
    if (strcmp(name, TRANSFER_ENCODING) == 0)
        return http_err_invalid_argument;

    if (res->state > ress_headers)
        return http_err_invalid_state;

    map_prepend(&res->headers, name, value);
    return http_success;
}

static http_err_t res_send_status(const http_res_t res[static 1])
{
    res_assert_valid_ptr(res);
    assert(res->state == ress_status);

    const char *status_str = http_status_str(res->status);
    assert(status_str);

    int err = write_all_fmt(res->sfd, HTTP_VERSION_STR " %u %s" CRLF,
                            res->status, status_str);
    if (err == -1)
        return http_err_write;

    return http_success;
}

static http_err_t res_ensure_sent_status(http_res_t res[static 1])
{
    res_assert_valid_ptr(res);

    if (res->state > ress_status)
        return http_success;

    assert(res->state == ress_status);

    http_err_t retval = res_send_status(res);
    res->state = ress_headers;
    return retval;
}

static inline int write_header(int sfd, const char name[static 1],
                               const char value[static 1])
{
    // TODO: validate proper encoding
    return write_all_fmt(sfd, "%s: %s" CRLF, name, value);
}

static http_err_t res_send_headers(http_res_t res[static 1])
{
    assert(res->state == ress_headers);

    for (map_t *hdr = res->headers; hdr; hdr = hdr->next) {
        if (write_header(res->sfd, hdr->name, hdr->value) == -1)
            return http_err_write;
    }

    if (write_header(res->sfd, TRANSFER_ENCODING, "chunked") == -1)
        return http_err_write;

    if (write_all_fmt(res->sfd, CRLF) == -1)
        return http_err_write;

    return http_success;
}

static http_err_t res_ensure_sent_headers(http_res_t res[static 1])
{
    res_assert_valid_ptr(res);

    if (res->state > ress_headers)
        return http_success;

    res_ensure_sent_status(res);

    assert(res->state == ress_headers);

    http_err_t retval = res_send_headers(res);
    res->state = ress_body;
    return retval;
}

http_err_t http_res_send(http_res_t *res, const void *data, size_t n)
{
    if (!res)
        return http_err_invalid_argument;

    res_assert_valid(*res);

    if (n > 0 && !data)
        return http_err_invalid_argument;

    res_ensure_sent_headers(res);

    if (write_all_fmt(res->sfd, "%X" CRLF, n) == -1)
        return http_err_write;

    if (write_all(res->sfd, data, n) == -1)
        return http_err_write;

    if (write_all_fmt(res->sfd, CRLF) == -1)
        return http_err_write;

    return http_success;
}

http_err_t http_res_text(http_res_t *res, const char *s)
{
    return http_res_send(res, s, strlen(s));
}

static http_err_t res_end_inner(http_res_t res[static 1])
{
    static constexpr char CHUNK_END[] = "0" CRLF CRLF;

    res_assert_valid_ptr(res);
    assert(res->state == ress_body);

    if (write_all(res->sfd, CHUNK_END, strlen(CHUNK_END)) == -1)
        return http_err_write;

    close(res->sfd);
    res->sfd = -1;
    return http_success;
}

http_err_t http_res_end(http_res_t *res)
{
    if (!res)
        return http_err_invalid_argument;

    res_assert_valid_ptr(res);
    res_ensure_sent_headers(res);

    if (res->state >= ress_closed)
        return http_err_invalid_state;

    res_end_inner(res);

    return http_success;
}

struct path_t {
    path_t *next;
    char *seg;
};

[[nodiscard]] static path_t *path_init(path_t *path, const char *src,
                                       size_t len)
{
    if (path) {
        char *seg = strdup_n(src, len);
        if (!seg)
            return nullptr;

        *path = (path_t){};
        path->seg = seg;
    }

    return path;
}

[[nodiscard]] static path_t *path_create(const char *src, size_t len)
{
    return path_init(calloc(1, sizeof(path_t)), src, len);
}

static int path_parse(const char *input, path_t **out_path)
{
    // TODO: actually comply with url standard
    assert(out_path);

    if (!input)
        return -1;

    path_t **tail = out_path;
    size_t l = 0;

    for (size_t r = 0;; ++r) {
        assert(l <= r);

        if (input[r] == '/' || !input[r]) {
            if (r != l) {
                *tail = path_create(input + l, r - l);
                ASSERT(*tail);
                tail = &(*tail)->next;
            }

            l = r + 1;
        }

        if (!input[r])
            break;
    }

    return 0;
}

static void path_destroy(path_t *path);

static void path_deinit(path_t *path)
{
    if (path) {
        free(path->seg);
        path_destroy(path->next);
        *path = (path_t){};
    }
}

static void path_destroy(path_t *path)
{
    path_deinit(path);
    free(path);
}

static void path_print(const path_t *path)
{
    if (!path)
        return;

    printf("/%s", path->seg);
    path_print(path->next);
}

typedef struct path_tree_entry_t path_tree_entry_t;
struct path_tree_entry_t {
    path_tree_entry_t *next;
    char *name;
    path_tree_t *tree;
};

struct path_tree_t {
    handler_t *handlers[http_method_count];
    path_tree_entry_t *entries;
};

[[nodiscard]] static path_tree_t *ptree_init(path_tree_t *ptree)
{
    if (ptree)
        *ptree = (path_tree_t){};

    return ptree;
}

[[nodiscard]] static path_tree_t *ptree_create()
{
    return ptree_init(calloc(1, sizeof(path_tree_t)));
}

static void ptree_deinit(path_tree_t *ptree);

static void ptree_destroy(path_tree_t *ptree)
{
    ptree_deinit(ptree);
    free(ptree);
}

static void ptree_deinit(path_tree_t *ptree)
{
    if (ptree) {
        auto cur = ptree->entries;
        while (cur) {
            auto next = cur->next;
            ptree_destroy(cur->tree);
            free(cur);
            cur = next;
        }

        *ptree = (path_tree_t){};
    }
}

static path_tree_t *ptree_find(path_tree_t *ptree, const path_t *path)
{
    if (!path)
        return ptree;

    if (!ptree)
        return nullptr;

    assert(path->seg);

    for (auto cur = ptree->entries; cur; cur = cur->next) {
        if (strcmp(cur->name, path->seg) == 0)
            return ptree_find(cur->tree, path->next);
    }

    return nullptr;
}

static path_tree_entry_t *ptreent_new(const char name[static 1])
{
    assert(name);

    path_tree_entry_t new_entry = {
        .next = nullptr,
        .name = strdup(name),
        .tree = nullptr,
    };
    ASSERT(new_entry.name);

    path_tree_entry_t *entry = calloc(1, sizeof(*entry));
    ASSERT(entry);

    memcpy(entry, &new_entry, sizeof(*entry));
    return entry;
}

static http_err_t ptree_insert(path_tree_t **ptree, const path_t *path,
                               http_method_t method, handler_t *handler)
{
    assert(ptree);
    assert(method_is_valid(method));
    assert(handler);

    if (!*ptree) {
        *ptree = ptree_create();
        ASSERT(*ptree);
    }

    if (!path) {
        if ((*ptree)->handlers[method])
            return http_err_occupied_route;

        (*ptree)->handlers[method] = handler;
        return http_success;
    }

    auto entry = &(*ptree)->entries;
    while (*entry && strcmp((*entry)->name, path->seg) != 0)
        entry = &(*entry)->next;

    if (!*entry) {
        *entry = ptreent_new(path->seg);
        ASSERT(*entry);
    }

    return ptree_insert(&(*entry)->tree, path->next, method, handler);
}

http_server_t *http_server_init(http_server_t *server, const void *state,
                                size_t state_len)
{
    if (server) {
        *server = (http_server_t){};

        server->state = memdup(state, state_len);
        if (!server->state)
            return nullptr;
    }

    return server;
}

void http_server_deinit(http_server_t *server)
{
    if (server) {
        ptree_destroy(server->handlers);
        free(server->state);
        *server = (http_server_t){};
    }
}

http_err_t http_server_route(http_server_t *server, const char *path,
                             http_method_t method, handler_t *handler)
{
    if (!server || !handler || !method_is_valid(method))
        return http_err_invalid_argument;

    path_t *path_root = nullptr;
    if (path_parse(path, &path_root) == -1)
        return http_err_invalid_path;

    http_err_t retval =
        ptree_insert(&server->handlers, path_root, method, handler);

    path_destroy(path_root);
    return retval;
}

static int bound_socket(const char host[static 1], const char port[static 1])
{
    assert(host);
    assert(port);

    struct addrinfo hints = {
        .ai_family = AF_UNSPEC, // allow either ipv4 or ipv6
        .ai_socktype = SOCK_STREAM, // to use tcp
        .ai_protocol = 0,
        .ai_flags = AI_V4MAPPED | AI_ADDRCONFIG,
    };

    struct addrinfo *result = nullptr;
    int s = getaddrinfo(host, port, &hints, &result);
    if (s != 0)
        return -1;

    int sfd = -1;
    struct addrinfo *rp = nullptr;

    for (rp = result; rp; rp = rp->ai_next) {
        sfd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (sfd == -1)
            continue;

        if (bind(sfd, rp->ai_addr, rp->ai_addrlen) == 0)
            break;

        close(sfd);
    }

    freeaddrinfo(result);
    result = nullptr;

    if (!rp)
        return -1;

    return sfd;
}

[[nodiscard]] static bool method_parse(buf_reader_t brd[static 1],
                                       http_method_t *out_method)
{
    brd_assert_valid_ptr(brd);

    char buf[8] = {};
    size_t i = 0;

    while (i < sizeof(buf) - 1) {
        int c = brd_peek(brd);
        if (c == EOF || isspace(c))
            break;

        brd_read(brd);

        assert(c <= CHAR_MAX);
        buf[i++] = (char)c;
    }

    static const struct {
        char *name;
        http_method_t val;
    } TABLE[] = {
        {   "GET",    http_get},
        {  "POST",   http_post},
        {   "PUT",    http_put},
        { "PATCH",  http_patch},
        {"DELETE", http_delete},
    };

    for (size_t i = 0; i < countof(TABLE); ++i) {
        if (strcmp(buf, TABLE[i].name) == 0) {
            if (out_method)
                *out_method = TABLE[i].val;
            return true;
        }
    }

    return false;
}

static void req_deinit(request_t *req)
{
    if (req) {
        map_destroy(req->headers);
        map_destroy(req->query);
        path_destroy(req->path);
    }
}

[[nodiscard]] static bool request_parse(buf_reader_t brd[static 1],
                                        request_t *out_req)
{
    brd_assert_valid_ptr(brd);

    http_method_t method = {};
    if (!method_parse(brd, &method))
        return false;

    if (out_req) {
        out_req->method = method;
    }

    return true;
}

static void default_404_handler(request_t req, http_res_t *res,
                                [[maybe_unused]] void *state)
{
    http_res_status(res, http_not_found);
}

static void default_405_handler(request_t req, http_res_t *res,
                                [[maybe_unused]] void *state)
{
    http_res_status(res, http_method_not_allowed);
}

static void server_handle(http_server_t server[static 1], int client_sfd)
{
    assert(server);
    assert(client_sfd >= 0);

    buf_reader_t brd = {};
    assert(brd_init(client_sfd, &brd));

    request_t req = {};
    if (!request_parse(&brd, &req))
        goto cleanup_1;

    handler_t *handler = nullptr;
    path_tree_t *route = ptree_find(server->handlers, req.path);

    if (!route) {
        handler = default_404_handler;
    } else {
        handler = route->handlers[req.method];
        if (!handler)
            handler = default_405_handler;
    }

    assert(handler);

    http_res_t res = {
        .headers = nullptr,
        .status = http_ok,
        .sfd = client_sfd,
        .state = ress_status,
    };

    handler(req, &res, server->state);

    if (res.state < ress_closed)
        assert(http_res_end(&res) == http_success);

    res_deinit(&res);
    req_deinit(&req);
cleanup_1:
    brd_deinit(&brd);
}

static _Atomic(bool) server_exit = false;

static void signal_handler(int sig)
{
    assert(sig == SIGINT);
    server_exit = true;
}

http_err_t http_server_listen(http_server_t *server, const char *host,
                              const char *port)
{
    if (!server || !host || !port)
        return http_err_invalid_argument;

    int sfd = bound_socket(host, port);
    if (sfd == -1)
        return http_err_bind;

    http_err_t err = http_success;

    if (listen(sfd, LISTEN_BACKLOG) == -1) {
        err = http_err_listen;
        goto err_cleanup_1;
    }

    if (signal(SIGINT, signal_handler) == SIG_ERR) {
        err = http_err_signal;
        goto err_cleanup_1;
    }

    while (!server_exit) {
        request_t req = {};
        socklen_t addr_len = sizeof(req.addr);

        int client_sfd = accept(sfd, (struct sockaddr *)&req.addr, &addr_len);
        assert(addr_len == sizeof(req.addr));

        if (client_sfd == -1)
            continue;

        server_handle(server, client_sfd);
    }

    printf("shutting down...\n");

    assert(err == http_success);
    return err;

err_cleanup_1:
    close(sfd);
    return err;
}

#include <assert.h>
#include <http_server.h>
#include <stdio.h>
#include <stdlib.h>

#define HOST "127.0.0.1"
#define PORT "8080"

typedef struct {
    int count;
} app_state_t;

void handle_index(request_t req, http_res_t *res, void *ptr)
{
    (void)req;

    app_state_t *state = ptr;
    printf("count: %d\n", ++state->count);
    http_res_text(res, "hello");
    http_res_end(res);
}

void handle_foo(request_t req, http_res_t *res, void *ptr)
{
    (void)req;
    (void)ptr;
    printf("foo\n");
    http_res_text(res, "hello foo");
}

void handle_foobar(request_t req, http_res_t *res, void *ptr)
{
    (void)req;
    (void)ptr;
    printf("foobar\n");
    http_res_text(res, "hello foobar");
}

void handle_baz(request_t req, http_res_t *res, void *ptr)
{
    (void)req;
    (void)ptr;
    printf("baz\n");
    http_res_text(res, "hello baz");
}

int main()
{
    int retval = EXIT_SUCCESS;

    app_state_t init_state = {.count = 0};
    http_server_t server = {};
    assert(http_server_init(&server, &init_state, sizeof(init_state)));

    assert(http_server_route(&server, "/", http_get, handle_index) ==
           http_success);
    assert(http_server_route(&server, "/foo", http_get, handle_foo) ==
           http_success);
    assert(http_server_route(&server, "/foo/bar", http_get, handle_foobar) ==
           http_success);
    assert(http_server_route(&server, "/baz", http_get, handle_baz) ==
           http_success);

    printf("Listening on " HOST ":" PORT "...\n");
    http_err_t err = http_server_listen(&server, HOST, PORT);

    if (err != http_success) {
        fprintf(stderr, "Error: %s\n", http_strerror(err));
        retval = EXIT_FAILURE;
    }

    http_server_deinit(&server);

    // job_channel_t jchn = {};
    // if (!jchn_init(&jchn)) {
    //     fprintf(stderr, "jchn_init");
    //     retval = EXIT_FAILURE;
    //     goto cleanup_2;
    // }

    // thrd_t thrds[THRD_COUNT] = {};
    // worker_ctx_t worker_ctxs[THRD_COUNT] = {};

    // for (size_t i = 0; i < THRD_COUNT; ++i) {
    //     worker_ctxs[i].thrd_id = i;
    //     worker_ctxs[i].job_chn = &jchn;
    //     thrd_create(&thrds[i], worker_thread, &worker_ctxs[i]);
    // }

    // while (true) {
    //     struct sockaddr_in addr = {};
    //     socklen_t addr_len = sizeof(addr);
    //     int client_sfd =
    //         accept(server_sfd, (struct sockaddr *)&addr, &addr_len);
    //     if (client_sfd == -1)
    //         continue;
    //
    //     job_t job = {.client_sfd = client_sfd};
    //     jchn_send(&jchn, job);
    // }

    //     jchn_kill_tx(&jchn);
    //
    //     for (size_t i = 0; i < THRD_COUNT; ++i)
    //         thrd_join(thrds[i], nullptr);
    //
    //     jchn_deinit(&jchn);
    // cleanup_2:
    //     close(server_sfd);
    // cleanup_1:
    return retval;
}

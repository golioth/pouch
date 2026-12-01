/*
 * Copyright (c) 2026 Golioth, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* Included to reach its static functions and variables */
#include "client.c"

#include <string.h>

#include <zephyr/ztest.h>

#include "stubs.h"

#define LARGE_BODY_LEN 600

BUILD_ASSERT(LARGE_BODY_LEN > CONFIG_POUCH_HTTP_RCV_BUF_SIZE, "a large body takes several reads");

static char large_body[LARGE_BODY_LEN + 1];
static char large_response[64 + LARGE_BODY_LEN + 1];

static const char *const headers_and_body[] = {
    "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n0123456789",
    NULL,
};

static const char *const headers_then_body[] = {
    "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n",
    "0123456789",
    NULL,
};

static struct server
{
    int sock;
    /* Sent after the request, one segment at a time; NULL-terminated */
    const char *const *response;
    /* Close the connection after the response */
    bool hang_up;
    bool started;
    int err;
} server;

K_THREAD_STACK_DEFINE(server_stack, 4096);
static struct k_thread server_thread;

/* Reads the request up to the last-chunk and the empty line that end its body */
static int read_request(int sock)
{
    static const char end[] = "\r\n0\r\n\r\n";
    char tail[sizeof(end) - 1] = {0};

    while (memcmp(tail, end, sizeof(tail)) != 0)
    {
        char c;

        if (zsock_recv(sock, &c, 1, 0) != 1)
        {
            return -EIO;
        }

        memmove(tail, tail + 1, sizeof(tail) - 1);
        tail[sizeof(tail) - 1] = c;
    }

    return 0;
}

static int send_all(int sock, const void *buf, size_t len)
{
    const uint8_t *p = buf;

    while (len > 0)
    {
        ssize_t ret = zsock_send(sock, p, len, 0);
        if (ret <= 0)
        {
            return -EIO;
        }
        p += ret;
        len -= ret;
    }

    return 0;
}

static void server_entry(void *p1, void *p2, void *p3)
{
    server.err = read_request(server.sock);

    for (size_t i = 0; server.err == 0 && server.response[i] != NULL; i++)
    {
        if (i > 0)
        {
            /* Let the client read each segment on its own */
            k_sleep(K_MSEC(50));
        }

        server.err = send_all(server.sock, server.response[i], strlen(server.response[i]));
    }

    if (server.hang_up)
    {
        zsock_close(server.sock);
        server.sock = -1;
    }
}

static int sync_uplink(void)
{
    int sv[2];

    zassert_ok(zsock_socketpair(AF_UNIX, SOCK_STREAM, 0, sv), "socketpair: %d", errno);

    _sock = sv[0];
    server.sock = sv[1];
    server.started = true;
    k_thread_create(&server_thread,
                    server_stack,
                    K_THREAD_STACK_SIZEOF(server_stack),
                    server_entry,
                    NULL,
                    NULL,
                    NULL,
                    K_PRIO_PREEMPT(0),
                    0,
                    K_NO_WAIT);

    int err = send_pouch_uplink(&_sync_ctx);

    zassert_ok(k_thread_join(&server_thread, K_SECONDS(10)));
    zassert_ok(server.err);
    return err;
}

static void close_socket_pair(void)
{
    if (_sock >= 0)
    {
        zsock_close(_sock);
        _sock = -1;
    }
    if (server.sock >= 0)
    {
        zsock_close(server.sock);
        server.sock = -1;
    }
}

static void assert_started_and_finished_once(void)
{
    zassert_equal(stubs.downlink_starts, 1, "downlink started %d times", stubs.downlink_starts);
    zassert_equal(stubs.downlink_finishes,
                  1,
                  "downlink finished %d times",
                  stubs.downlink_finishes);
}

static void assert_downlink(const char *data)
{
    size_t len = strlen(data);

    assert_started_and_finished_once();
    zassert_equal(stubs.downlink_len, len, "downlink %zu != %zu", stubs.downlink_len, len);
    zassert_mem_equal(stubs.downlink, data, len);
}

ZTEST(http_transport, test_downlink_in_one_read)
{
    server.response = headers_and_body;

    zassert_ok(sync_uplink());
    assert_downlink("0123456789");
}

ZTEST(http_transport, test_downlink_after_headers_alone)
{
    server.response = headers_then_body;

    zassert_ok(sync_uplink());
    assert_downlink("0123456789");
    zassert_true(stubs.empty_pushes > 0, "headers not read on their own");
}

ZTEST(http_transport, test_downlink_over_several_reads)
{
    static const char *const response[] = {large_response, NULL};

    server.response = response;

    zassert_ok(sync_uplink());
    assert_downlink(large_body);
}

ZTEST(http_transport, test_consecutive_syncs)
{
    server.response = headers_then_body;

    zassert_ok(sync_uplink());
    assert_downlink("0123456789");

    close_socket_pair();
    stubs_reset();
    server.response = headers_and_body;

    zassert_ok(sync_uplink());
    assert_downlink("0123456789");
}

ZTEST(http_transport, test_sync_after_hang_up_after_headers)
{
    static const char *const headers_only[] = {
        "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n",
        NULL,
    };

    server.response = headers_only;
    server.hang_up = true;

    zassert_not_ok(sync_uplink());
    assert_started_and_finished_once();

    close_socket_pair();
    stubs_reset();
    server.response = headers_then_body;
    server.hang_up = false;

    zassert_ok(sync_uplink());
    assert_downlink("0123456789");
}

static void *suite_setup(void)
{
    for (size_t i = 0; i < LARGE_BODY_LEN; i++)
    {
        large_body[i] = 'a' + i % 26;
    }

    snprintk(large_response,
             sizeof(large_response),
             "HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n%s",
             LARGE_BODY_LEN,
             large_body);

    return NULL;
}

static void before(void *f)
{
    stubs_reset();
    memset(&server, 0, sizeof(server));
    server.sock = -1;
}

static void after(void *f)
{
    if (server.started)
    {
        k_thread_abort(&server_thread);
    }
    close_socket_pair();
}

ZTEST_SUITE(http_transport, NULL, suite_setup, before, after, NULL);

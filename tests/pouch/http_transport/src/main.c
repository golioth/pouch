/*
 * Copyright (c) 2026 Golioth, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/net/http/client.h>
#include <zephyr/net/socket.h>

static int http_request_result;

static int record_http_request(int sock, struct http_request *req, int32_t timeout, void *user_data)
{
    http_request_result = http_client_req(sock, req, timeout, user_data);
    return http_request_result;
}

/* TCP and TLS sockets accept zero-length sends; the socket pair rejects them */
static ssize_t stream_send(int sock, const void *buf, size_t len, int flags)
{
    return len == 0 ? 0 : zsock_send(sock, buf, len, flags);
}

#define http_client_req record_http_request
#define zsock_send stream_send

/* Included to reach send_pouch_uplink() and _sock */
#include "client.c"

#undef zsock_send
#undef http_client_req

#include <stdlib.h>

#include <zephyr/ztest.h>

#include "stubs.h"

#define MAX_CHUNKS 32

static const char *const ok_response[] = {
    "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n",
    NULL,
};

static uint8_t uplink[512];

/* Request as decoded by the server end of the socket pair */
static struct server
{
    int sock;
    /* Sent after the request, one segment at a time; NULL-terminated */
    const char *const *response;
    /* Close the connection after the response */
    bool hang_up;
    bool chunked;
    bool terminated;
    int err;
    uint8_t body[sizeof(uplink)];
    size_t body_len;
    size_t chunks[MAX_CHUNKS];
    size_t chunk_count;
} server;

K_THREAD_STACK_DEFINE(server_stack, 4096);
static struct k_thread server_thread;

static int recv_all(int sock, void *buf, size_t len)
{
    uint8_t *p = buf;

    while (len > 0)
    {
        ssize_t ret = zsock_recv(sock, p, len, 0);
        if (ret <= 0)
        {
            return -EIO;
        }
        p += ret;
        len -= ret;
    }

    return 0;
}

/* Reads one CRLF-terminated line, without the CRLF */
static int read_line(int sock, char *line, size_t size)
{
    size_t len = 0;

    while (true)
    {
        char c;

        if (recv_all(sock, &c, 1))
        {
            return -EIO;
        }

        if (c == '\n' && len > 0 && line[len - 1] == '\r')
        {
            line[len - 1] = '\0';
            return len - 1;
        }

        if (len == size - 1)
        {
            return -ENOMEM;
        }
        line[len++] = c;
    }
}

static int read_request(int sock)
{
    char line[128];
    int len;

    len = read_line(sock, line, sizeof(line));
    if (len < 0 || strncmp(line, "POST /.g/pouch ", 15) != 0)
    {
        return -EBADMSG;
    }

    while ((len = read_line(sock, line, sizeof(line))) > 0)
    {
        if (strcmp(line, "Transfer-Encoding: chunked") == 0)
        {
            server.chunked = true;
        }
    }
    if (len < 0)
    {
        return len;
    }

    /* RFC 9112 7.1: chunks, then a zero-size last-chunk and an empty trailer section */
    while (true)
    {
        char *end;

        len = read_line(sock, line, sizeof(line));
        if (len <= 0)
        {
            return -EBADMSG;
        }

        size_t size = strtoul(line, &end, 16);
        if (*end != '\0' || server.chunk_count == MAX_CHUNKS
            || server.body_len + size > sizeof(server.body))
        {
            return -EBADMSG;
        }
        server.chunks[server.chunk_count++] = size;

        if (size == 0)
        {
            break;
        }

        if (recv_all(sock, &server.body[server.body_len], size))
        {
            return -EIO;
        }
        server.body_len += size;

        if (read_line(sock, line, sizeof(line)) != 0)
        {
            return -EBADMSG;
        }
    }

    if (read_line(sock, line, sizeof(line)) != 0)
    {
        return -EBADMSG;
    }
    server.terminated = true;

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
            server.err = k_sem_take(&downlink_fragment_received, K_SECONDS(1));
            if (server.err)
            {
                break;
            }
        }

        server.err = send_all(server.sock, server.response[i], strlen(server.response[i]));
    }

    if (server.hang_up)
    {
        zsock_close(server.sock);
        server.sock = -1;
    }
}

static int sync_uplink(const struct fill_step *steps, size_t step_count)
{
    int sv[2];

    zassert_ok(zsock_socketpair(AF_UNIX, SOCK_STREAM, 0, sv), "socketpair: %d", errno);

    stubs.steps = steps;
    stubs.step_count = step_count;
    stubs.uplink = uplink;

    _sock = sv[0];
    server.sock = sv[1];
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

    http_request_result = 0;
    int err = send_pouch_uplink(&_sync_ctx);

    zassert_ok(k_thread_join(&server_thread, K_SECONDS(10)));
    return err;
}

static void assert_nothing_after_request(void)
{
    struct zsock_pollfd pfd = {
        .fd = server.sock,
        .events = ZSOCK_POLLIN,
    };

    /* The socket pair ignores ZSOCK_MSG_DONTWAIT */
    if (zsock_poll(&pfd, 1, 0) != 0)
    {
        char extra[16] = {0};
        ssize_t len = zsock_recv(server.sock, extra, sizeof(extra) - 1, 0);

        zassert_unreachable("%zd bytes after the request body: \"%s\"", len, extra);
    }
}

static void assert_uplink(size_t len)
{
    zassert_ok(server.err);
    zassert_true(server.chunked);
    zassert_true(server.terminated);
    zassert_equal(server.body_len, len, "body %zu != %zu", server.body_len, len);
    zassert_mem_equal(server.body, uplink, len);

    zassert_true(server.chunk_count > 0);
    for (size_t i = 0; i < server.chunk_count - 1; i++)
    {
        zassert_not_equal(server.chunks[i], 0, "empty chunk %zu ends the body early", i);
    }

    assert_nothing_after_request();

    zassert_equal(stubs.step, stubs.step_count);
    zassert_equal(stubs.pouch_opens, 1);
    zassert_equal(stubs.pouch_closes, 1);
}

ZTEST(http_transport, test_last_fill_with_data)
{
    static const struct fill_step steps[] = {
        {64, POUCH_MORE_DATA},
        {20, POUCH_NO_MORE_DATA},
    };

    zassert_ok(sync_uplink(steps, ARRAY_SIZE(steps)));
    assert_uplink(84);
}

ZTEST(http_transport, test_last_fill_empty)
{
    static const struct fill_step steps[] = {
        {64, POUCH_MORE_DATA},
        {30, POUCH_MORE_DATA},
        {0, POUCH_NO_MORE_DATA},
    };

    zassert_ok(sync_uplink(steps, ARRAY_SIZE(steps)));
    assert_uplink(94);
}

ZTEST(http_transport, test_empty_pouch)
{
    static const struct fill_step steps[] = {
        {0, POUCH_NO_MORE_DATA},
    };

    zassert_ok(sync_uplink(steps, ARRAY_SIZE(steps)));
    assert_uplink(0);
}

ZTEST(http_transport, test_empty_fill_while_open)
{
    static const struct fill_step steps[] = {
        {0, POUCH_MORE_DATA},
        {0, POUCH_MORE_DATA},
        {40, POUCH_MORE_DATA},
        {0, POUCH_MORE_DATA},
        {64, POUCH_MORE_DATA},
        {0, POUCH_MORE_DATA},
        {20, POUCH_NO_MORE_DATA},
    };

    zassert_ok(sync_uplink(steps, ARRAY_SIZE(steps)));
    assert_uplink(124);
    zassert_equal(stubs.queue_waits, 4);
}

static const struct fill_step one_fill[] = {
    {20, POUCH_NO_MORE_DATA},
};

static const char *const complete_downlink[] = {
    "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n0123456789",
    NULL,
};

static const char *const split_downlink[] = {
    "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n01234",
    "56789",
    NULL,
};

static const char *const partial_downlink[] = {
    "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n01234",
    NULL,
};

ZTEST(http_transport, test_downlink)
{
    server.response = split_downlink;

    zassert_ok(sync_uplink(one_fill, ARRAY_SIZE(one_fill)));
    assert_uplink(20);

    zassert_equal(stubs.downlink_len, 10);
    zassert_mem_equal(stubs.downlink, "0123456789", 10);
    zassert_false(stubs.downlink_open);
}

ZTEST(http_transport, test_downlink_rejected_in_final_read)
{
    server.response = complete_downlink;
    stubs.push_err = -ENOTSUP;
    stubs.push_err_at = 10;

    int err = sync_uplink(one_fill, ARRAY_SIZE(one_fill));

    zassert_equal(err, -ENOTSUP, "sync: %d", err);
    zassert_true(server.terminated);
    zassert_equal(stubs.push_failed_at, 10);
    zassert_equal(stubs.pushes_after_err, 0);
    zassert_false(stubs.downlink_open);
    zassert_equal(_sock, -1);
}

ZTEST(http_transport, test_downlink_rejected_before_final_read)
{
    server.response = partial_downlink;
    stubs.push_err = -ENOTSUP;

    int err = sync_uplink(one_fill, ARRAY_SIZE(one_fill));

    zassert_equal(err, -ENOTSUP, "sync: %d", err);
    zassert_equal(http_request_result, -ECONNABORTED, "HTTP client: %d", http_request_result);
    zassert_true(server.terminated);
    zassert_equal(stubs.pushes_after_err, 0);
    zassert_false(stubs.downlink_open);
    zassert_equal(_sock, -1);
}

ZTEST(http_transport, test_downlink_start_error)
{
    stubs.downlink_start_err = -ENOMEM;

    int err = sync_uplink(one_fill, ARRAY_SIZE(one_fill));

    zassert_equal(err, -ENOMEM, "sync: %d", err);
    zassert_true(server.terminated);
    zassert_equal(stubs.downlink_starts, 1);
    zassert_equal(stubs.downlink_pushes, 0);
    zassert_false(stubs.downlink_open);
    zassert_equal(_sock, -1);
}

ZTEST(http_transport, test_sync_after_rejected_downlink)
{
    server.response = complete_downlink;
    stubs.push_err = -ENOTSUP;
    stubs.push_err_at = 10;
    atomic_set_bit(client_flags, FLAG_SERVER_CERT_DOWNLOADED);
    atomic_set_bit(client_flags, FLAG_POUCH_CERT_UPLOADED);

    int err = sync_uplink(one_fill, ARRAY_SIZE(one_fill));

    zassert_equal(err, -ENOTSUP, "sync: %d", err);
    zassert_false(stubs.downlink_open);
    zassert_equal(stubs.uplink_finishes, 1);
    zassert_false(atomic_test_bit(client_flags, FLAG_SERVER_CERT_DOWNLOADED));
    zassert_false(atomic_test_bit(client_flags, FLAG_POUCH_CERT_UPLOADED));

    struct zsock_pollfd pfd = {
        .fd = server.sock,
        .events = ZSOCK_POLLIN,
    };
    char byte;
    zassert_equal(zsock_poll(&pfd, 1, 0), 1, "peer did not close the socket");
    zassert_equal(zsock_recv(server.sock, &byte, sizeof(byte), 0), 0, "expected EOF");

    zsock_close(server.sock);
    stubs_reset();
    memset(&server, 0, sizeof(server));
    server.response = split_downlink;

    zassert_ok(sync_uplink(one_fill, ARRAY_SIZE(one_fill)));
    assert_uplink(20);
    zassert_equal(stubs.downlink_len, 10);
    zassert_mem_equal(stubs.downlink, "0123456789", 10);
}

ZTEST(http_transport, test_error_status)
{
    static const char *const response[] = {
        "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\n\r\nnot found",
        NULL,
    };

    server.response = response;

    int err = sync_uplink(one_fill, ARRAY_SIZE(one_fill));

    zassert_equal(err, -EINVAL, "sync: %d", err);
    zassert_true(server.terminated);
    zassert_equal(stubs.downlink_starts, 0);
    zassert_equal(_sock, -1);
}

ZTEST(http_transport, test_no_response)
{
    static const char *const response[] = {NULL};

    server.response = response;
    server.hang_up = true;

    int err = sync_uplink(one_fill, ARRAY_SIZE(one_fill));

    /* http_client_req() reports the closed connection as a final response with status 0 */
    zassert_equal(err, -EINVAL, "sync: %d", err);
    zassert_true(server.terminated);
    zassert_equal(_sock, -1);
}

ZTEST(http_transport, test_hang_up_mid_body)
{
    server.response = partial_downlink;
    server.hang_up = true;

    int err = sync_uplink(one_fill, ARRAY_SIZE(one_fill));

    zassert_true(err == -EBADMSG || err == -ECONNRESET, "sync: %d", err);
    zassert_ok(server.err);
    zassert_true(server.terminated);
    zassert_equal(stubs.downlink_len, 5);
    zassert_mem_equal(stubs.downlink, "01234", 5);
    zassert_false(stubs.downlink_open);
    zassert_equal(_sock, -1);
}

static void *suite_setup(void)
{
    for (size_t i = 0; i < sizeof(uplink); i++)
    {
        uplink[i] = (uint8_t) (i * 7 + 1);
    }
    return NULL;
}

static void before(void *f)
{
    stubs_reset();
    memset(&server, 0, sizeof(server));
    server.sock = -1;
    server.response = ok_response;
}

static void after(void *f)
{
    if (_sock >= 0)
    {
        zsock_close(_sock);
        _sock = -1;
    }
    if (server.sock >= 0)
    {
        zsock_close(server.sock);
    }
}

ZTEST_SUITE(http_transport, NULL, suite_setup, before, after, NULL);

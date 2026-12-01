/*
 * Copyright (c) 2026 Golioth, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <string.h>

#include <sys/errno.h>
#include <zephyr/kernel.h>
#include <zephyr/net/socket.h>
#include <zephyr/net/http/client.h>
#include <zephyr/net/tls_credentials.h>
#include <zephyr/net/conn_mgr_monitor.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/clock.h>

#include <pouch/transport/http/client.h>
#include <pouch/transport/certificate.h>
#include <pouch/transport/downlink.h>
#include <pouch/transport/uplink.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(pouch_http);

#define HTTP_TIMEOUT_MS (CONFIG_POUCH_HTTP_TIMEOUT_S * MSEC_PER_SEC)
#define HTTP_PATH_POUCH "/.g/pouch"
#define HTTP_PATH_SERVER_CERT "/.g/server-cert"
#define HTTP_PATH_DEVICE_CERT "/.g/device-cert"

enum client_flag
{
    FLAG_SERVER_CERT_DOWNLOADED,
    FLAG_POUCH_CERT_UPLOADED,
    FLAG_SYNCING,
    FLAG_DOWNLINK_STARTED,
    FLAG_COUNT,
};

static ATOMIC_DEFINE(client_flags, FLAG_COUNT);

K_EVENT_DEFINE(pouch_http_client_events);
#define HTTP_CLIENT_CONN_READY BIT(0)

static int _sock = -1;
static sec_tag_t _sec_tag;

static struct sync_context
{
    struct http_request *req;

    uint32_t rcv_offset;
    int response_err;

    uint8_t recv_buf[CONFIG_POUCH_HTTP_RCV_BUF_SIZE];
    uint8_t scratch[CONFIG_POUCH_HTTP_SCRATCH_BUF_SIZE];
} _sync_ctx;

static struct get_server_cert_context
{
    uint8_t cert_buf[CONFIG_POUCH_HTTP_SERVER_CRT_MAX_SIZE];
    size_t pos;
} _server_cert_ctx;

static void l4_event_handler(uint64_t event,
                             struct net_if *iface,
                             void *info,
                             size_t info_length,
                             void *user_data)
{
    switch (event)
    {
        case NET_EVENT_L4_CONNECTED:
            k_event_post(&pouch_http_client_events, HTTP_CLIENT_CONN_READY);
            break;
        case NET_EVENT_L4_DISCONNECTED:
            k_event_clear(&pouch_http_client_events, HTTP_CLIENT_CONN_READY);
            break;
        default:
            break;
    }
}

NET_MGMT_REGISTER_EVENT_HANDLER(l4_cb,
                                (NET_EVENT_L4_CONNECTED | NET_EVENT_L4_DISCONNECTED),
                                l4_event_handler,
                                NULL);

static int pouch_server_cert_response_callback(struct http_response *rsp,
                                               enum http_final_call final_data,
                                               void *user_data)
{
    LOG_DBG("Received http cert response %d bytes with code %i",
            rsp->data_len,
            rsp->http_status_code);

    int err = 0;

    if (!IN_RANGE(rsp->http_status_code, 200, 299))
    {
        LOG_ERR("Failed to fetch server cert: %u", rsp->http_status_code);
        return -EIO;
    }

    if (false == rsp->body_found)
    {
        LOG_ERR("Failed to find HTTP body");
        return -EINVAL;
    }

    struct get_server_cert_context *ctx = user_data;

    if (ctx->pos + rsp->body_frag_len > sizeof(ctx->cert_buf))
    {
        LOG_ERR("Server cert too large for buffer");
        return -ENOMEM;
    }

    memcpy(ctx->cert_buf + ctx->pos, rsp->body_frag_start, rsp->body_frag_len);
    ctx->pos += rsp->body_frag_len;

    if (HTTP_DATA_FINAL == final_data)
    {
        struct pouch_cert cert = {
            .buffer = ctx->cert_buf,
            .size = ctx->pos,
        };

        err = pouch_server_certificate_set(&cert);
        if (0 != err)
        {
            LOG_ERR("Failed to set server certificate: %d", err);
            return err;
        }

        atomic_set_bit(client_flags, FLAG_SERVER_CERT_DOWNLOADED);
    }

    return err;
}

static int pouch_http_device_cert_callback(struct http_response *rsp,
                                           enum http_final_call final_data,
                                           void *user_data)
{
    int err = 0;

    if (!IN_RANGE(rsp->http_status_code, 200, 299))
    {
        LOG_ERR("Failed to upload Pouch cert: %u", rsp->http_status_code);
        err = -EIO;
    }
    else
    {
        atomic_set_bit(client_flags, FLAG_POUCH_CERT_UPLOADED);
    }

    return err;
}

static int pouch_http_response_callback(struct http_response *rsp,
                                        enum http_final_call final_data,
                                        void *user_data)
{
    LOG_DBG("Received http response %d bytes with code %i", rsp->data_len, rsp->http_status_code);
    struct sync_context *ctx = user_data;

    if (!IN_RANGE(rsp->http_status_code, 200, 299))
    {
        LOG_ERR("HTTP request failed: %u", rsp->http_status_code);
        ctx->response_err = -EINVAL;
        return ctx->response_err;
    }

    if (false == atomic_test_and_set_bit(client_flags, FLAG_DOWNLINK_STARTED))
    {
        int err = pouch_downlink_start();
        if (err)
        {
            LOG_ERR("Failed to open downlink: %d", err);
            ctx->response_err = err;
            return ctx->response_err;
        }
    }

    int err = pouch_downlink_push(rsp->body_frag_start, rsp->body_frag_len);
    if (err)
    {
        LOG_ERR("Downlink failed: %d", err);
        ctx->response_err = err;
        return ctx->response_err;
    }

    ctx->rcv_offset += rsp->body_frag_len;

    if (HTTP_DATA_FINAL == final_data)
    {
        LOG_INF("Received final downlink block: %zu bytes", ctx->rcv_offset);
        pouch_downlink_finish();
    }

    return 0;
}

static int get_data_from_pouch(uint8_t *buf, size_t *buf_len, bool *is_last)
{
    int err;
    enum pouch_result res = POUCH_ERROR;
    const size_t buf_size = *buf_len;

    while (true)
    {
        *buf_len = buf_size; /* restore buf_len after each loop because it's in/out */
        res = pouch_uplink_fill(buf, buf_len);
        if (POUCH_ERROR == res)
        {
            LOG_ERR("Error getting pouch data: %d", res);
            return -EINVAL;
        }

        if ((0 != *buf_len) || (POUCH_NO_MORE_DATA == res))
        {
            *is_last = (POUCH_NO_MORE_DATA == res) ? true : false;
            return 0;
        }

        err = pouch_wait_for_queue(POUCH_MSEC_INTERNAL(100));
        if (0 != err)
        {
            LOG_ERR("Failed to receive uplink blocks");
            return err;
        }
    }
}

/* A blocking send may write less than len, e.g. up to the TCP send window or one TLS record */
static int sendall(int sock, const void *buf, size_t len)
{
    const uint8_t *p = buf;

    while (len > 0)
    {
        ssize_t ret = zsock_send(sock, p, len, 0);
        if (0 > ret)
        {
            return -errno;
        }
        if (0 == ret)
        {
            return -EIO;
        }

        p += ret;
        len -= ret;
    }

    return 0;
}

/**
 * Callback for the http_client to supply uplink data
 *
 * The Pouch uplink size is unknown when the HTTP request starts. This callback will be run once by
 * the http_client and should call zsock_send() as many times as necessary to transfer all
 * chunk-encoded data.
 */
static int pouch_http_payload_callback(int sock, struct http_request *req, void *user_data)
{
    struct sync_context *sync = user_data;

    LOG_INF("HTTP Client requesting payload");

    int err;
    size_t pouch_data_len;
    bool is_last = false;
    size_t payload_size = 0;
    char chunk_header[16];
    int chunk_header_len;

    err = pouch_uplink_start();
    if (0 != err)
    {
        LOG_ERR("Failed to start uplink");
        return err;
    }

    err = pouch_uplink_pouch_open();
    if (0 != err)
    {
        LOG_ERR("Failed to open uplink pouch: %d", err);
        return err;
    }

    while (false == is_last)
    {
        pouch_data_len = sizeof(sync->scratch);
        err = get_data_from_pouch(sync->scratch, &pouch_data_len, &is_last);
        if (0 != err)
        {
            goto finish_with_error;
        }

        /* A zero-size chunk is the last-chunk and ends the body (RFC 9112 7.1) */
        if (0 == pouch_data_len)
        {
            break;
        }

        /* Write HEX_CHUNK_SIZE + CRLF to start chunk */
        chunk_header_len =
            snprintk(chunk_header, sizeof(chunk_header), "%X\r\n", (int) pouch_data_len);
        if (0 > chunk_header_len)
        {
            LOG_ERR("Failed to format chunk size");
            err = -EINVAL;
            goto finish_with_error;
        }

        err = sendall(sock, chunk_header, chunk_header_len);
        if (0 != err)
        {
            LOG_ERR("Failed to send chunk header: %d", err);
            goto finish_with_error;
        }
        payload_size += chunk_header_len;

        err = sendall(sock, sync->scratch, pouch_data_len);
        if (0 != err)
        {
            LOG_ERR("Failed to send data: %d", err);
            goto finish_with_error;
        }
        payload_size += pouch_data_len;

        /* Write CRLF to complete chunk */
        err = sendall(sock, "\r\n", 2);
        if (0 != err)
        {
            LOG_ERR("Failed to send chunk footer: %d", err);
            goto finish_with_error;
        }
        payload_size += 2;
    }

    /* Write 0 block to finish chunk post */
    err = sendall(sock, "0\r\n\r\n", 5);
    if (0 != err)
    {
        LOG_ERR("Failed to finish chunk post: %d", err);
        goto finish_with_error;
    }
    payload_size += 5;

    LOG_INF("Uplink chunks sent: %zu bytes", payload_size);
    err = 0;

finish_with_error:
    pouch_uplink_pouch_close();
    return err;
}

static int pouch_http_set_sockopt_tls(int sock, sec_tag_t sec_tag)
{
    int ret = zsock_setsockopt(sock, SOL_TLS, TLS_SEC_TAG_LIST, &sec_tag, sizeof(sec_tag_t));
    if (ret < 0)
    {
        return -errno;
    }

    ret = zsock_setsockopt(sock,
                           SOL_TLS,
                           TLS_HOSTNAME,
                           CONFIG_POUCH_HTTP_GW_URI,
                           sizeof(CONFIG_POUCH_HTTP_GW_URI));
    if (ret < 0)
    {
        return -errno;
    }

    return 0;
}

static int setup_socket(sec_tag_t sec_tag, k_timeout_t wait_for_conn)
{
    static struct zsock_addrinfo hints;
    struct zsock_addrinfo *addrs;
    int ret;
    int err = 0;
    _sock = -1;

    if (0 == k_event_wait(&pouch_http_client_events, HTTP_CLIENT_CONN_READY, false, wait_for_conn))
    {
        LOG_ERR("Timeout awaiting connection");
        return -ETIMEDOUT;
    }

    atomic_clear_bit(client_flags, FLAG_SYNCING);

    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    ret = zsock_getaddrinfo(CONFIG_POUCH_HTTP_GW_URI, CONFIG_POUCH_HTTP_GW_PORT, &hints, &addrs);

    if (ret < 0)
    {
        LOG_ERR("Failed to resolve address (%s:%s) %d",
                CONFIG_POUCH_HTTP_GW_URI,
                CONFIG_POUCH_HTTP_GW_PORT,
                ret);
        return ret;
    }

    _sock = zsock_socket(addrs->ai_family, addrs->ai_socktype, IPPROTO_TLS_1_2);
    if (_sock < 0)
    {
        err = -errno;
        LOG_ERR("Failed to create socket: %d", err);
        goto finish;
    }

    err = pouch_http_set_sockopt_tls(_sock, sec_tag);
    if (err)
    {
        LOG_ERR("Failed to set TLS socket options: %d", err);
        goto finish;
    }

    ret = zsock_connect(_sock, addrs->ai_addr, addrs->ai_addrlen);
    if (ret < 0)
    {
        err = -errno;
        LOG_ERR("Failed to connect to socket: %d", err);
    }

finish:
    if (err)
    {
        if (_sock >= 0)
        {
            zsock_close(_sock);
            _sock = -1;
        }
    }
    if (addrs)
    {
        zsock_freeaddrinfo(addrs);
    }

    return err;
}

static void close_socket(void)
{
    pouch_downlink_finish();
    pouch_uplink_finish();
    zsock_close(_sock);
    _sock = -1;
    atomic_clear_bit(client_flags, FLAG_POUCH_CERT_UPLOADED);
    atomic_clear_bit(client_flags, FLAG_SERVER_CERT_DOWNLOADED);
}

int pouch_http_client_init(sec_tag_t sec_tag, k_timeout_t wait_for_conn)
{
    close_socket();
    _sec_tag = sec_tag;
    return 0;
}

static int fetch_server_cert(struct sync_context *sync)
{
    if (true == atomic_test_bit(client_flags, FLAG_SERVER_CERT_DOWNLOADED))
    {
        return 0;
    }

    struct get_server_cert_context *cert_ctx = &_server_cert_ctx;
    cert_ctx->pos = 0;

    struct http_request req = {
        .method = HTTP_GET,
        .url = HTTP_PATH_SERVER_CERT,
        .host = CONFIG_POUCH_HTTP_GW_URI,
        .port = CONFIG_POUCH_HTTP_GW_PORT,
        .protocol = "HTTP/1.1",
        .response = pouch_server_cert_response_callback,
        .recv_buf = sync->recv_buf,
        .recv_buf_len = sizeof(sync->recv_buf),
    };

    int ret = http_client_req(_sock, &req, HTTP_TIMEOUT_MS, cert_ctx);
    if (ret < 0)
    {
        LOG_ERR("Failed to send HTTP request for server cert");
        close_socket();
        return ret;
    }

    if (false == atomic_test_bit(client_flags, FLAG_SERVER_CERT_DOWNLOADED))
    {
        return -EIO;
    }

    LOG_INF("Server certificate fetch complete.");
    return 0;
}

static int upload_pouch_cert(struct sync_context *sync)
{
    if (true == atomic_test_bit(client_flags, FLAG_POUCH_CERT_UPLOADED))
    {
        return 0;
    }

    struct pouch_cert device_cert;
    int err = pouch_device_certificate_get(&device_cert);
    if (0 != err)
    {
        LOG_ERR("Unable to read pouch device certificate: %d", err);
        return err;
    }

    sync->rcv_offset = 0;

    struct http_request req = {
        .method = HTTP_POST,
        .url = HTTP_PATH_DEVICE_CERT,
        .host = CONFIG_POUCH_HTTP_GW_URI,
        .port = CONFIG_POUCH_HTTP_GW_PORT,
        .protocol = "HTTP/1.1",
        .content_type_value = "application/octet-stream",
        .payload = device_cert.buffer,
        .payload_len = device_cert.size,
        .response = pouch_http_device_cert_callback,
        .recv_buf = sync->recv_buf,
        .recv_buf_len = sizeof(sync->recv_buf),
    };

    int ret = http_client_req(_sock, &req, HTTP_TIMEOUT_MS, sync);
    if (ret < 0)
    {
        LOG_ERR("Failed to send HTTP request: %d", errno);
        close_socket();
        return ret;
    }

    if (false == atomic_test_bit(client_flags, FLAG_POUCH_CERT_UPLOADED))
    {
        return -EIO;
    }

    LOG_INF("Pouch certificate upload complete.");
    return 0;
}

static int send_pouch_uplink(struct sync_context *sync)
{
    const char *headers[] = {"Transfer-Encoding: chunked\r\n", NULL};

    sync->rcv_offset = 0;
    atomic_clear_bit(client_flags, FLAG_DOWNLINK_STARTED);
    sync->response_err = 0;

    struct http_request req = {
        .method = HTTP_POST,
        .url = HTTP_PATH_POUCH,
        .host = CONFIG_POUCH_HTTP_GW_URI,
        .port = CONFIG_POUCH_HTTP_GW_PORT,
        .protocol = "HTTP/1.1",
        .header_fields = headers,
        .content_type_value = "application/octet-stream",
        .payload = NULL,
        .payload_len = 0,
        .payload_cb = pouch_http_payload_callback,
        .response = pouch_http_response_callback,
        .recv_buf = sync->recv_buf,
        .recv_buf_len = sizeof(sync->recv_buf),
    };

    int ret = http_client_req(_sock, &req, HTTP_TIMEOUT_MS, sync);

    /* http_client_req() ignores the result of the HTTP_DATA_FINAL callback and reports a failed
     * HTTP_DATA_MORE callback as -ECONNABORTED.
     */
    if (0 != sync->response_err)
    {
        ret = sync->response_err;
    }

    if (ret < 0)
    {
        LOG_ERR("Failed to send HTTP request: %d", ret);
        close_socket();
        return ret;
    }

    return 0;
}

int pouch_http_client_sync(k_timeout_t wait_for_conn)
{
    struct sync_context *sync = &_sync_ctx;
    int err;

    if (0 == k_event_wait(&pouch_http_client_events, HTTP_CLIENT_CONN_READY, false, wait_for_conn))
    {
        LOG_INF("Sync skipped, no connection available");
        return -ETIMEDOUT;
    }

    if (0 > _sock)
    {
        if (0 >= _sec_tag)
        {
            /* Sec Tag needs to be set by pouch_http_client_init() */
            LOG_ERR("sec tag not set; run transport init");
            return -ENOENT;
        }

        err = setup_socket(_sec_tag, wait_for_conn);
        if (0 != err)
        {
            LOG_ERR("Failed to setup socket: %d", err);
            close_socket();
            return err;
        }
    }

    if (true == atomic_test_and_set_bit(client_flags, FLAG_SYNCING))
    {
        POUCH_LOG_WRN("Sync already in progress, aborting.");
        return -EACCES;
    }

    err = fetch_server_cert(sync);
    if (0 != err)
    {
        LOG_ERR("Failed to download server certificate: %d", err);
        goto clear_and_return;
    }

    err = upload_pouch_cert(sync);
    if (0 != err)
    {
        LOG_ERR("Failed to upload Pouch certificate: %d", err);
        goto clear_and_return;
    }

    err = send_pouch_uplink(sync);
    if (0 != err)
    {
        LOG_ERR("Failed to send Pouch uplink: %d", err);
        goto clear_and_return;
    }

clear_and_return:
    atomic_clear_bit(client_flags, FLAG_SYNCING);
    return err;
}

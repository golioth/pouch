/*
 * Copyright (c) 2026 Golioth, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* Every esp_http_client and pouch transport function client.c calls is mapped to a fake here */
#define esp_http_client_cleanup fake_esp_http_client_cleanup
#define esp_http_client_close fake_esp_http_client_close
#define esp_http_client_get_errno fake_esp_http_client_get_errno
#define esp_http_client_get_status_code fake_esp_http_client_get_status_code
#define esp_http_client_init fake_esp_http_client_init
#define esp_http_client_open fake_esp_http_client_open
#define esp_http_client_perform fake_esp_http_client_perform
#define esp_http_client_set_header fake_esp_http_client_set_header
#define esp_http_client_set_method fake_esp_http_client_set_method
#define esp_http_client_set_post_field fake_esp_http_client_set_post_field
#define esp_http_client_set_url fake_esp_http_client_set_url
#define esp_http_client_write fake_esp_http_client_write
#define pouch_downlink_finish fake_pouch_downlink_finish
#define pouch_downlink_push fake_pouch_downlink_push
#define pouch_downlink_start fake_pouch_downlink_start
#define pouch_server_certificate_set fake_pouch_server_certificate_set
#define pouch_uplink_fill fake_pouch_uplink_fill
#define pouch_uplink_finish fake_pouch_uplink_finish
#define pouch_uplink_pouch_close fake_pouch_uplink_pouch_close
#define pouch_uplink_pouch_open fake_pouch_uplink_pouch_open
#define pouch_uplink_start fake_pouch_uplink_start
#define pouch_wait_for_queue fake_pouch_wait_for_queue

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include <esp_http_client.h>
#include <unity.h>

#include <pouch/transport/certificate.h>
#include <pouch/transport/downlink.h>
#include <pouch/transport/http/client.h>
#include <pouch/transport/uplink.h>

#include "client.c"

struct fill_step
{
    const char *data;
    enum pouch_result res;
};

static struct
{
    const struct fill_step *fill_script;
    size_t fill_len;
    size_t fill_pos;
    /* After an empty fill of an open pouch, a fill before pouch_wait_for_queue() is a spin */
    bool waiting_for_queue;
    int spin_violations;
    int wait_calls;
    int wait_ret;

    int uplink_finish_calls;

    const char *const *downlink_script;
    size_t downlink_len;
    int downlink_push_calls;
    int downlink_push_fail_at;
    int downlink_finish_calls;

    esp_http_client_config_t config;
    char url[128];
    esp_http_client_method_t method;
    char requests[128];
    bool pouch_request;
    bool opened;
    const char *content_type;
    const char *open_content_type;
    const char *post_data;
    int post_len;
    const char *open_post_data;
    const char *device_cert_content_type;
    const char *device_cert_post_data;
    int device_cert_post_len;
    esp_err_t set_url_ret;
    esp_err_t set_header_ret;
    esp_err_t open_ret;
    int open_write_len;
    esp_err_t cert_perform_ret;
    esp_err_t pouch_perform_ret;
    int client_errno;
    int pouch_perform_calls;

    int write_calls;
    int write_fail_at;
    int write_fail_ret;

    char sent[2048];
    size_t sent_len;
} fake;

static int fake_client_storage;
#define FAKE_CLIENT ((esp_http_client_handle_t) (&fake_client_storage))

/* ---- pouch core ---- */

enum pouch_result fake_pouch_uplink_fill(uint8_t *dst, size_t *len)
{
    if (fake.waiting_for_queue)
    {
        fake.spin_violations++;
    }

    if (fake.fill_pos >= fake.fill_len)
    {
        *len = 0;
        return POUCH_ERROR;
    }

    const struct fill_step *step = &fake.fill_script[fake.fill_pos++];
    size_t n = strlen(step->data);
    if (n > *len)
    {
        abort();
    }

    memcpy(dst, step->data, n);
    *len = n;
    fake.waiting_for_queue = (0 == n) && (POUCH_MORE_DATA == step->res);
    return step->res;
}

int fake_pouch_wait_for_queue(pouch_timeout_t timeout)
{
    fake.wait_calls++;
    fake.waiting_for_queue = false;
    return fake.wait_ret;
}

int fake_pouch_uplink_start(void)
{
    return 0;
}

int fake_pouch_uplink_pouch_open(void)
{
    return 0;
}

int fake_pouch_uplink_pouch_close(void)
{
    return 0;
}

void fake_pouch_uplink_finish(void)
{
    fake.uplink_finish_calls++;
}

int fake_pouch_server_certificate_set(const struct pouch_cert *cert)
{
    return 0;
}

int fake_pouch_downlink_start(void)
{
    return 0;
}

int fake_pouch_downlink_push(const void *buf, size_t buf_len)
{
    fake.downlink_push_calls++;
    return (fake.downlink_push_calls == fake.downlink_push_fail_at) ? -ENOMEM : 0;
}

void fake_pouch_downlink_finish(void)
{
    fake.downlink_finish_calls++;
}

/* ---- esp_http_client ---- */

esp_http_client_handle_t fake_esp_http_client_init(const esp_http_client_config_t *config)
{
    fake.config = *config;
    fake.content_type = NULL;
    fake.post_data = NULL;
    fake.post_len = 0;
    return FAKE_CLIENT;
}

esp_err_t fake_esp_http_client_set_url(esp_http_client_handle_t client, const char *url)
{
    /* Fail only the /.g/pouch request, so that the certificate requests still succeed */
    if ((ESP_OK != fake.set_url_ret) && (NULL != strstr(url, "/.g/pouch")))
    {
        return fake.set_url_ret;
    }

    strncpy(fake.url, url, sizeof(fake.url) - 1);
    fake.pouch_request = (NULL != strstr(url, "/.g/pouch"));
    return ESP_OK;
}

esp_err_t fake_esp_http_client_set_method(esp_http_client_handle_t client,
                                          esp_http_client_method_t method)
{
    fake.method = method;
    return ESP_OK;
}

static const char *method_name(esp_http_client_method_t method)
{
    switch (method)
    {
        case HTTP_METHOD_GET:
            return "GET";
        case HTTP_METHOD_POST:
            return "POST";
        default:
            return "OTHER";
    }
}

/* Appends "<method> <path>\n" to fake.requests; records what the certificate upload sends */
static void send_request(void)
{
    size_t used = strlen(fake.requests);
    snprintf(fake.requests + used,
             sizeof(fake.requests) - used,
             "%s %s\n",
             method_name(fake.method),
             strstr(fake.url, "/.g/"));

    if (NULL != strstr(fake.url, "/.g/device-cert"))
    {
        fake.device_cert_content_type = fake.content_type;
        fake.device_cert_post_data = fake.post_data;
        fake.device_cert_post_len = fake.post_len;
    }
}

esp_err_t fake_esp_http_client_set_header(esp_http_client_handle_t client,
                                          const char *key,
                                          const char *value)
{
    if (ESP_OK != fake.set_header_ret)
    {
        return fake.set_header_ret;
    }

    if (0 == strcmp(key, "Content-Type"))
    {
        /* A NULL value deletes the header, and deleting an absent header fails */
        if ((NULL == value) && (NULL == fake.content_type))
        {
            return ESP_ERR_NOT_FOUND;
        }
        fake.content_type = value;
    }
    return ESP_OK;
}

/* Like esp_http_client: without data, deletes Content-Type; with data, fails if it is unset */
esp_err_t fake_esp_http_client_set_post_field(esp_http_client_handle_t client,
                                              const char *data,
                                              int len)
{
    fake.post_data = data;
    fake.post_len = (NULL != data) ? len : 0;

    if (NULL == data)
    {
        return fake_esp_http_client_set_header(client, "Content-Type", NULL);
    }

    return (NULL != fake.content_type) ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t fake_esp_http_client_open(esp_http_client_handle_t client, int write_len)
{
    send_request();
    fake.open_write_len = write_len;
    fake.open_content_type = fake.content_type;
    fake.open_post_data = fake.post_data;
    fake.opened = (ESP_OK == fake.open_ret);
    return fake.open_ret;
}

int fake_esp_http_client_write(esp_http_client_handle_t client, const char *buffer, int len)
{
    if (!fake.opened)
    {
        return ESP_FAIL;
    }

    fake.write_calls++;
    /* The failing write sends half of the buffer before it fails */
    int copy = (fake.write_calls == fake.write_fail_at) ? len / 2 : len;

    if (fake.sent_len + copy > sizeof(fake.sent))
    {
        abort();
    }
    memcpy(fake.sent + fake.sent_len, buffer, copy);
    fake.sent_len += copy;
    return (fake.write_calls == fake.write_fail_at) ? fake.write_fail_ret : len;
}

static void dispatch(esp_http_client_event_id_t id, const char *data)
{
    esp_http_client_event_t evt = {
        .event_id = id,
        .client = FAKE_CLIENT,
        .data = (void *) data,
        .data_len = data ? strlen(data) : 0,
        .user_data = fake.config.user_data,
    };
    fake.config.event_handler(&evt);
}

esp_err_t fake_esp_http_client_perform(esp_http_client_handle_t client)
{
    fake.opened = false;

    if (!fake.pouch_request)
    {
        send_request();
        if (ESP_OK != fake.cert_perform_ret)
        {
            return fake.cert_perform_ret;
        }
        if (NULL != strstr(fake.url, "/.g/server-cert"))
        {
            dispatch(HTTP_EVENT_ON_DATA, "CERT");
        }
        dispatch(HTTP_EVENT_ON_FINISH, NULL);
        return ESP_OK;
    }

    fake.pouch_perform_calls++;
    if (ESP_OK != fake.pouch_perform_ret)
    {
        return fake.pouch_perform_ret;
    }

    for (size_t i = 0; i < fake.downlink_len; i++)
    {
        dispatch(HTTP_EVENT_ON_DATA, fake.downlink_script[i]);
    }
    dispatch(HTTP_EVENT_ON_FINISH, NULL);
    return ESP_OK;
}

int fake_esp_http_client_get_status_code(esp_http_client_handle_t client)
{
    return 200;
}

int fake_esp_http_client_get_errno(esp_http_client_handle_t client)
{
    return fake.client_errno;
}

esp_err_t fake_esp_http_client_close(esp_http_client_handle_t client)
{
    fake.opened = false;
    dispatch(HTTP_EVENT_DISCONNECTED, NULL);
    return ESP_OK;
}

esp_err_t fake_esp_http_client_cleanup(esp_http_client_handle_t client)
{
    return ESP_OK;
}

/* ---- helpers ---- */

static struct mtls_credentials creds = {
    .client_cert_der = "D",
    .client_cert_der_len = 1,
    .client_key_der = "K",
    .client_key_der_len = 1,
};

static void reset(const struct fill_step *steps, size_t n)
{
    memset(&fake, 0, sizeof(fake));
    fake.fill_script = steps;
    fake.fill_len = n;
    fake.client_errno = ECONNRESET;
    http_client_transport_init(&creds);
}

#define CHUNKED_UNTERMINATED -1
#define CHUNKED_MALFORMED -2

/*
 * Decode an HTTP/1.1 chunked body without extensions or trailers.
 *
 * Returns the number of bytes up to and including the last-chunk,
 * CHUNKED_UNTERMINATED if the body ends before the last-chunk does, or
 * CHUNKED_MALFORMED if it is malformed.
 */
static long decode_chunked(const char *in, size_t in_len, char *out, size_t *out_len)
{
    size_t pos = 0;
    *out_len = 0;

    while (pos < in_len)
    {
        char *end;
        unsigned long size = strtoul(in + pos, &end, 16);
        if (end == (in + pos))
        {
            return CHUNKED_MALFORMED;
        }
        if (((size_t) (end - in) + 2) > in_len)
        {
            return CHUNKED_UNTERMINATED;
        }
        if (('\r' != end[0]) || ('\n' != end[1]))
        {
            return CHUNKED_MALFORMED;
        }
        pos = (end - in) + 2;

        if ((pos + size + 2) > in_len)
        {
            return CHUNKED_UNTERMINATED;
        }
        if (('\r' != in[pos + size]) || ('\n' != in[pos + size + 1]))
        {
            return CHUNKED_MALFORMED;
        }
        if (0 == size)
        {
            return pos + 2;
        }
        memcpy(out + *out_len, in + pos, size);
        *out_len += size;
        pos += size + 2;
    }

    return CHUNKED_UNTERMINATED;
}

static void assert_body(const char *want)
{
    char body[sizeof(fake.sent)];
    size_t body_len;

    long used = decode_chunked(fake.sent, fake.sent_len, body, &body_len);
    TEST_ASSERT_EQUAL_MESSAGE(fake.sent_len, used, "body does not end at the last-chunk");
    TEST_ASSERT_EQUAL_size_t(strlen(want), body_len);
    if (0 != body_len)
    {
        TEST_ASSERT_EQUAL_MEMORY(want, body, body_len);
    }
}

static void assert_body_unterminated(void)
{
    char body[sizeof(fake.sent)];
    size_t body_len;

    TEST_ASSERT_EQUAL(CHUNKED_UNTERMINATED,
                      decode_chunked(fake.sent, fake.sent_len, body, &body_len));
}

static void sync_and_assert_body(const struct fill_step *steps, size_t n, const char *want)
{
    reset(steps, n);

    TEST_ASSERT_EQUAL_INT(0, http_client_transport_sync());
    TEST_ASSERT_EQUAL_INT(-1, fake.open_write_len);
    assert_body(want);
    TEST_ASSERT_EQUAL_INT(0, fake.spin_violations);
    TEST_ASSERT_EQUAL_size_t(n, fake.fill_pos);
}

/* ---- uplink ---- */

static const struct fill_step one_fill[] = {
    {"AAAA", POUCH_NO_MORE_DATA},
};

static const struct fill_step two_syncs[] = {
    {"AAAA", POUCH_NO_MORE_DATA},
    {"BBBB", POUCH_NO_MORE_DATA},
};

void test_http_uplink_single_fill(void)
{
    sync_and_assert_body(one_fill, 1, "AAAA");
}

void test_http_uplink_no_data(void)
{
    static const struct fill_step steps[] = {
        {"", POUCH_NO_MORE_DATA},
    };
    sync_and_assert_body(steps, 1, "");
}

void test_http_uplink_empty_fill_while_open(void)
{
    static const struct fill_step steps[] = {
        {"AAAA", POUCH_MORE_DATA},
        {"", POUCH_MORE_DATA},
        {"BBBB", POUCH_MORE_DATA},
        {"CC", POUCH_NO_MORE_DATA},
    };
    sync_and_assert_body(steps, 4, "AAAABBBBCC");
    TEST_ASSERT_EQUAL_INT(1, fake.wait_calls);
}

void test_http_uplink_empty_first_fills(void)
{
    static const struct fill_step steps[] = {
        {"", POUCH_MORE_DATA},
        {"", POUCH_MORE_DATA},
        {"AAAA", POUCH_NO_MORE_DATA},
    };
    sync_and_assert_body(steps, 3, "AAAA");
}

void test_http_uplink_empty_last_fill(void)
{
    static const struct fill_step steps[] = {
        {"AAAA", POUCH_MORE_DATA},
        {"", POUCH_NO_MORE_DATA},
    };
    sync_and_assert_body(steps, 2, "AAAA");
}

void test_http_uplink_queue_timeout(void)
{
    static const struct fill_step steps[] = {
        {"AAAA", POUCH_MORE_DATA},
        {"", POUCH_MORE_DATA},
        {"BBBB", POUCH_NO_MORE_DATA},
    };
    reset(steps, 3);
    fake.wait_ret = -EBUSY;

    TEST_ASSERT_LESS_THAN_INT(0, http_client_transport_sync());
    TEST_ASSERT_EQUAL_size_t(2, fake.fill_pos);
    assert_body_unterminated();
    TEST_ASSERT_EQUAL_INT(0, fake.pouch_perform_calls);
    TEST_ASSERT_EQUAL_INT(1, fake.uplink_finish_calls);
}

/* ---- esp_err_t results ---- */

void test_http_open_error_fails_sync(void)
{
    reset(one_fill, 1);
    fake.open_ret = ESP_ERR_HTTP_CONNECT;

    TEST_ASSERT_LESS_THAN_INT(0, http_client_transport_sync());
    TEST_ASSERT_EQUAL_size_t(0, fake.fill_pos);
    TEST_ASSERT_EQUAL_INT(0, fake.pouch_perform_calls);
    TEST_ASSERT_EQUAL_INT(1, fake.uplink_finish_calls);
}

void test_http_perform_error_fails_sync(void)
{
    reset(one_fill, 1);
    fake.pouch_perform_ret = ESP_ERR_HTTP_INCOMPLETE_DATA;

    TEST_ASSERT_LESS_THAN_INT(0, http_client_transport_sync());
    TEST_ASSERT_EQUAL_INT(1, fake.uplink_finish_calls);
}

void test_http_cert_error_without_errno_fails_sync(void)
{
    reset(one_fill, 1);
    fake.cert_perform_ret = ESP_FAIL;
    fake.client_errno = 0;

    TEST_ASSERT_LESS_THAN_INT(0, http_client_transport_sync());
    TEST_ASSERT_EQUAL_size_t(0, fake.fill_pos);
}

void test_http_cert_error_without_transport_fails_sync(void)
{
    reset(one_fill, 1);
    fake.cert_perform_ret = ESP_ERR_HTTP_INVALID_TRANSPORT;
    fake.client_errno = -1;

    TEST_ASSERT_EQUAL_INT(-EIO, http_client_transport_sync());
    TEST_ASSERT_EQUAL_size_t(0, fake.fill_pos);
}

void test_http_set_url_error_fails_sync(void)
{
    reset(one_fill, 1);
    fake.set_url_ret = ESP_ERR_NO_MEM;

    TEST_ASSERT_LESS_THAN_INT(0, http_client_transport_sync());
    TEST_ASSERT_EQUAL_size_t(0, fake.fill_pos);
    TEST_ASSERT_EQUAL_INT(0, fake.pouch_perform_calls);
}

void test_http_set_header_error_fails_sync(void)
{
    reset(one_fill, 1);
    fake.set_header_ret = ESP_ERR_NO_MEM;

    TEST_ASSERT_LESS_THAN_INT(0, http_client_transport_sync());
    TEST_ASSERT_EQUAL_size_t(0, fake.fill_pos);
}

/* ---- requests ---- */

static void sync_again_and_assert_body(const char *want)
{
    fake.sent_len = 0;
    fake.requests[0] = '\0';

    TEST_ASSERT_EQUAL_INT(0, http_client_transport_sync());
    assert_body(want);
}

void test_http_requests(void)
{
    reset(one_fill, 1);

    TEST_ASSERT_EQUAL_INT(0, http_client_transport_sync());
    TEST_ASSERT_EQUAL_STRING(
        "GET /.g/server-cert\n"
        "POST /.g/device-cert\n"
        "POST /.g/pouch\n",
        fake.requests);
}

void test_http_second_sync(void)
{
    reset(two_syncs, 2);
    TEST_ASSERT_EQUAL_INT(0, http_client_transport_sync());

    sync_again_and_assert_body("BBBB");
    TEST_ASSERT_EQUAL_STRING("POST /.g/pouch\n", fake.requests);
}

void test_http_sync_after_failed_sync(void)
{
    reset(two_syncs, 2);
    fake.pouch_perform_ret = ESP_ERR_HTTP_INCOMPLETE_DATA;
    TEST_ASSERT_LESS_THAN_INT(0, http_client_transport_sync());

    fake.pouch_perform_ret = ESP_OK;
    sync_again_and_assert_body("BBBB");
}

void test_http_device_cert_request(void)
{
    reset(one_fill, 1);

    TEST_ASSERT_EQUAL_INT(0, http_client_transport_sync());
    TEST_ASSERT_EQUAL_STRING("application/octet-stream", fake.device_cert_content_type);
    TEST_ASSERT_EQUAL_PTR(creds.client_cert_der, fake.device_cert_post_data);
    TEST_ASSERT_EQUAL_INT(creds.client_cert_der_len, fake.device_cert_post_len);
}

void test_http_uplink_request(void)
{
    reset(one_fill, 1);

    TEST_ASSERT_EQUAL_INT(0, http_client_transport_sync());
    TEST_ASSERT_EQUAL_STRING("application/octet-stream", fake.open_content_type);
    TEST_ASSERT_NULL(fake.open_post_data);
}

void test_http_uplink_request_after_failed_sync(void)
{
    reset(two_syncs, 2);
    fake.open_ret = ESP_ERR_HTTP_CONNECT;

    TEST_ASSERT_LESS_THAN_INT(0, http_client_transport_sync());
    fake.open_ret = ESP_OK;
    fake.open_content_type = NULL;

    TEST_ASSERT_EQUAL_INT(0, http_client_transport_sync());
    TEST_ASSERT_EQUAL_STRING("application/octet-stream", fake.open_content_type);
}

/* ---- writes ---- */

/* Writes for one_fill: chunk header, chunk data, chunk CRLF, last-chunk */
#define ONE_FILL_DATA_WRITE 2
#define ONE_FILL_LAST_CHUNK_WRITE 4

static int sync_with_failed_write(int fail_at, int fail_ret)
{
    reset(one_fill, 1);
    fake.write_fail_at = fail_at;
    fake.write_fail_ret = fail_ret;

    int result = http_client_transport_sync();

    TEST_ASSERT_LESS_THAN_INT(0, result);
    TEST_ASSERT_EQUAL_INT(0, fake.pouch_perform_calls);
    TEST_ASSERT_EQUAL_INT(1, fake.uplink_finish_calls);
    return result;
}

void test_http_write_timeout_fails_sync(void)
{
    TEST_ASSERT_EQUAL_INT(-ETIMEDOUT, sync_with_failed_write(ONE_FILL_DATA_WRITE, 0));
    assert_body_unterminated();
}

void test_http_write_error_fails_sync(void)
{
    sync_with_failed_write(ONE_FILL_DATA_WRITE, ESP_FAIL);
    assert_body_unterminated();
}

void test_http_last_chunk_write_timeout_fails_sync(void)
{
    TEST_ASSERT_EQUAL_INT(-ETIMEDOUT, sync_with_failed_write(ONE_FILL_LAST_CHUNK_WRITE, 0));
    assert_body_unterminated();
}

TEST_CASE("HTTP client", "[pouch][http]")
{
    RUN_TEST(test_http_uplink_single_fill);
    RUN_TEST(test_http_uplink_no_data);
    RUN_TEST(test_http_uplink_empty_fill_while_open);
    RUN_TEST(test_http_uplink_empty_first_fills);
    RUN_TEST(test_http_uplink_empty_last_fill);
    RUN_TEST(test_http_uplink_queue_timeout);
    RUN_TEST(test_http_open_error_fails_sync);
    RUN_TEST(test_http_perform_error_fails_sync);
    RUN_TEST(test_http_cert_error_without_errno_fails_sync);
    RUN_TEST(test_http_cert_error_without_transport_fails_sync);
    RUN_TEST(test_http_set_url_error_fails_sync);
    RUN_TEST(test_http_set_header_error_fails_sync);
    RUN_TEST(test_http_requests);
    RUN_TEST(test_http_second_sync);
    RUN_TEST(test_http_sync_after_failed_sync);
    RUN_TEST(test_http_device_cert_request);
    RUN_TEST(test_http_uplink_request);
    RUN_TEST(test_http_uplink_request_after_failed_sync);
    RUN_TEST(test_http_write_timeout_fails_sync);
    RUN_TEST(test_http_write_error_fails_sync);
    RUN_TEST(test_http_last_chunk_write_timeout_fails_sync);
}

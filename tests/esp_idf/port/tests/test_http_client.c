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
    bool pouch_request;
    bool opened;
    esp_err_t open_ret;
    int open_write_len;
    esp_err_t cert_perform_ret;
    esp_err_t pouch_perform_ret;
    int client_errno;
    int pouch_perform_calls;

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
    return FAKE_CLIENT;
}

esp_err_t fake_esp_http_client_set_url(esp_http_client_handle_t client, const char *url)
{
    strncpy(fake.url, url, sizeof(fake.url) - 1);
    fake.pouch_request = (NULL != strstr(url, "/.g/pouch"));
    return ESP_OK;
}

esp_err_t fake_esp_http_client_set_method(esp_http_client_handle_t client,
                                          esp_http_client_method_t method)
{
    return ESP_OK;
}

esp_err_t fake_esp_http_client_set_header(esp_http_client_handle_t client,
                                          const char *key,
                                          const char *value)
{
    return ESP_OK;
}

esp_err_t fake_esp_http_client_set_post_field(esp_http_client_handle_t client,
                                              const char *data,
                                              int len)
{
    return ESP_OK;
}

esp_err_t fake_esp_http_client_open(esp_http_client_handle_t client, int write_len)
{
    fake.open_write_len = write_len;
    fake.opened = (ESP_OK == fake.open_ret);
    return fake.open_ret;
}

int fake_esp_http_client_write(esp_http_client_handle_t client, const char *buffer, int len)
{
    if (!fake.opened)
    {
        return ESP_FAIL;
    }

    if (fake.sent_len + len > sizeof(fake.sent))
    {
        abort();
    }
    memcpy(fake.sent + fake.sent_len, buffer, len);
    fake.sent_len += len;
    return len;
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

TEST_CASE("HTTP client", "[pouch][http]")
{
    RUN_TEST(test_http_uplink_single_fill);
    RUN_TEST(test_http_uplink_no_data);
    RUN_TEST(test_http_uplink_empty_fill_while_open);
    RUN_TEST(test_http_uplink_empty_first_fills);
    RUN_TEST(test_http_uplink_empty_last_fill);
    RUN_TEST(test_http_uplink_queue_timeout);
}

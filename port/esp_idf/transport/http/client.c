/*
 * Copyright (c) 2026 Golioth, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <esp_log.h>
#define TAG "http_client"

#include <assert.h>
#include <errno.h>
#include <esp_http_client.h>
#include <esp_tls.h>
#include <string.h>

#include <pouch/port.h>
#include <pouch/transport/certificate.h>
#include <pouch/transport/downlink.h>
#include <pouch/transport/http/client.h>
#include <pouch/transport/uplink.h>

#define MAX_HTTP_RECV_BUFFER 512
#define MAX_HTTP_OUTPUT_BUFFER 2048

#define HTTP_TIMEOUT_MS (CONFIG_POUCH_HTTP_TIMEOUT_S * 1000)
#define HTTP_PATH_POUCH "/.g/pouch"
#define HTTP_PATH_SERVER_CERT "/.g/server-cert"
#define HTTP_PATH_DEVICE_CERT "/.g/device-cert"

struct get_server_cert_context
{
    uint8_t cert_buf[CONFIG_POUCH_HTTP_SERVER_CRT_MAX_SIZE];
    size_t pos;
};

enum sync_flag
{
    IN_USE_FLAG,
    SERVER_CERT_DOWNLOADED_BIT,
    POUCH_CERT_UPLOADED_BIT,
    DOWNLINK_IN_PROGRESS,
    SYNC_FLAG_COUNT,
};

static struct sync_context
{
    POUCH_ATOMIC_DEFINE(flags, SYNC_FLAG_COUNT);
    struct mtls_credentials *mtls_creds;
    struct get_server_cert_context server_cert;

    esp_http_client_handle_t client;
    http_event_handle_cb event_cb;
    char url_buf[CONFIG_POUCH_HTTP_CLIENT_URL_BUF_SIZE];

    uint8_t scratch[CONFIG_POUCH_HTTP_SCRATCH_BUF_SIZE];

    int64_t downlink_pos;
} _sync_ctx;

static void sync_context_init(struct sync_context *sync, struct mtls_credentials *mtls_creds)
{
    pouch_atomic_clear(sync->flags);
    sync->mtls_creds = mtls_creds;
    sync->client = NULL;
}

static int set_url(struct sync_context *sync, const char *path)
{
    int expected_len = snprintf(sync->url_buf,
                                sizeof(sync->url_buf),
                                "https://%s:%d%s",
                                CONFIG_POUCH_HTTP_GW_URI,
                                CONFIG_POUCH_HTTP_GW_PORT,
                                path);

    if (expected_len >= sizeof(sync->url_buf))
    {
        /* Adjust CONFIG_POUCH_HTTP_CLIENT_URL_BUF_SIZE */
        ESP_LOGE(TAG, "URL too long for buffer");
        return -ENOMEM;
    }

    return 0;
}

/* Without post_data, a POST has no body set; it can be streamed after esp_http_client_open() */
static int init_request(struct sync_context *sync,
                        const char *path,
                        esp_http_client_method_t method,
                        const char *post_data,
                        int post_len)
{
    int err = set_url(sync, path);
    if (0 != err)
    {
        return err;
    }

    esp_err_t ret = esp_http_client_set_url(sync->client, (char *) sync->url_buf);
    if (ESP_OK != ret)
    {
        goto setup_failed;
    }

    ret = esp_http_client_set_method(sync->client, method);
    if (ESP_OK != ret)
    {
        goto setup_failed;
    }

    if (HTTP_METHOD_POST != method)
    {
        return 0;
    }

    if (NULL == post_data)
    {
        /* Clearing the body deletes Content-Type, and returns ESP_ERR_NOT_FOUND if it is unset */
        ret = esp_http_client_set_post_field(sync->client, NULL, 0);
        if ((ESP_OK != ret) && (ESP_ERR_NOT_FOUND != ret))
        {
            goto setup_failed;
        }

        ret = esp_http_client_set_header(sync->client, "Content-Type", "application/octet-stream");
        if (ESP_OK != ret)
        {
            goto setup_failed;
        }

        return 0;
    }

    /* esp_http_client_set_post_field() with a body fails unless Content-Type is set */
    ret = esp_http_client_set_header(sync->client, "Content-Type", "application/octet-stream");
    if (ESP_OK != ret)
    {
        goto setup_failed;
    }

    ret = esp_http_client_set_post_field(sync->client, post_data, post_len);
    if (ESP_OK != ret)
    {
        goto setup_failed;
    }

    return 0;

setup_failed:
    ESP_LOGE(TAG, "Failed to set up request: %s", esp_err_to_name(ret));
    return (ESP_ERR_NO_MEM == ret) ? -ENOMEM : -EINVAL;
}

static esp_err_t pouch_server_cert_response_callback(esp_http_client_event_t *evt)
{
    if (NULL == evt->user_data)
    {
        ESP_LOGE(TAG, "Sync context is NULL");
        return ESP_FAIL;
    }

    struct sync_context *sync = (struct sync_context *) evt->user_data;

    if (HTTP_EVENT_ON_FINISH == evt->event_id)
    {
        ESP_LOGI(TAG, "Server cert downloaded: %zu bytes", sync->server_cert.pos);
        return ESP_OK;
    }

    if (HTTP_EVENT_ON_DATA == evt->event_id)
    {
        if (sync->server_cert.pos + evt->data_len > sizeof(sync->server_cert.cert_buf))
        {
            ESP_LOGE(TAG, "Server cert too large for buffer");
            return ESP_ERR_NO_MEM;
        }

        memcpy(sync->server_cert.cert_buf + sync->server_cert.pos, evt->data, evt->data_len);
        sync->server_cert.pos += evt->data_len;
    }

    return ESP_OK;
}

/* Negative errno for a failed request. esp_http_client_get_errno() is 0 for errors other than
 * socket errors, and -1 when the client has no transport yet */
static int client_errno(esp_http_client_handle_t client)
{
    int err = esp_http_client_get_errno(client);
    return (0 < err) ? -err : -EIO;
}

static int fetch_server_cert(struct sync_context *sync)
{
    if (true == pouch_atomic_test_bit(sync->flags, SERVER_CERT_DOWNLOADED_BIT))
    {
        return 0;
    }

    sync->server_cert.pos = 0;
    sync->event_cb = pouch_server_cert_response_callback;

    int err = init_request(sync, HTTP_PATH_SERVER_CERT, HTTP_METHOD_GET, NULL, 0);
    if (0 != err)
    {
        return err;
    }

    esp_err_t ret = esp_http_client_perform(sync->client);
    if (ESP_OK != ret)
    {
        ESP_LOGE(TAG, "Error performing http request %s", esp_err_to_name(ret));
        return client_errno(sync->client);
    }

    int status_code = esp_http_client_get_status_code(sync->client);
    if (!IN_RANGE(status_code, 200, 299))
    {
        ESP_LOGE(TAG, "Server cert HTTP request failed: status=%d", status_code);
        return -EIO;
    }

    if (sync->server_cert.pos == 0)
    {
        ESP_LOGE(TAG, "Server cert response body is empty");
        return -ENODATA;
    }

    struct pouch_cert cert = {
        .buffer = sync->server_cert.cert_buf,
        .size = sync->server_cert.pos,
    };

    err = pouch_server_certificate_set(&cert);
    if (0 != err)
    {
        ESP_LOGE(TAG, "Failed to set pouch server cert: %i", err);
        return err;
    }

    pouch_atomic_set_bit(sync->flags, SERVER_CERT_DOWNLOADED_BIT);
    return 0;
}

esp_err_t pouch_device_cert_response_callback(esp_http_client_event_t *evt)
{
    if (HTTP_EVENT_ON_FINISH == evt->event_id)
    {
        ESP_LOGI(TAG, "Device cert uploaded: %d", esp_http_client_get_status_code(evt->client));
    }

    return 0;
}

static int upload_pouch_cert(struct sync_context *sync)
{
    if (true == pouch_atomic_test_bit(sync->flags, POUCH_CERT_UPLOADED_BIT))
    {
        return 0;
    }

    struct pouch_cert device_cert = {
        .buffer = (uint8_t *) sync->mtls_creds->client_cert_der,
        .size = sync->mtls_creds->client_cert_der_len,
    };

    sync->server_cert.pos = 0;
    sync->event_cb = pouch_device_cert_response_callback;

    int err = init_request(sync,
                           HTTP_PATH_DEVICE_CERT,
                           HTTP_METHOD_POST,
                           (const char *) device_cert.buffer,
                           device_cert.size);
    if (0 != err)
    {
        return err;
    }

    esp_err_t ret = esp_http_client_perform(sync->client);
    if (ESP_OK != ret)
    {
        ESP_LOGE(TAG, "Error performing http request %s", esp_err_to_name(ret));
        return client_errno(sync->client);
    }

    int status_code = esp_http_client_get_status_code(sync->client);
    if (!IN_RANGE(status_code, 200, 299))
    {
        ESP_LOGE(TAG, "Device cert upload failed: status=%d", status_code);
        return -EIO;
    }

    pouch_atomic_set_bit(sync->flags, POUCH_CERT_UPLOADED_BIT);
    return 0;
}

esp_err_t pouch_uplink_response_callback(esp_http_client_event_t *evt)
{
    struct sync_context *sync = (struct sync_context *) evt->user_data;
    int err = 0;

    switch (evt->event_id)
    {
        case HTTP_EVENT_ON_DATA:
            if (false == pouch_atomic_test_and_set_bit(sync->flags, DOWNLINK_IN_PROGRESS))
            {
                /* This is the first downlink data */
                err = pouch_downlink_start();
                if (0 != err)
                {
                    ESP_LOGE(TAG, "Failed to open downlink: %i", err);
                    return ESP_FAIL;
                }
            }

            err = pouch_downlink_push(evt->data, evt->data_len);
            if (0 != err)
            {
                ESP_LOGE(TAG, "Failed to push downlink data: %i", err);
                return ESP_FAIL;
            }

            sync->downlink_pos += evt->data_len;

            /* Feed the watchdog timer between each payload (required for chunked get) */
            taskYIELD();
            return err;

        case HTTP_EVENT_DISCONNECTED:
        case HTTP_EVENT_ERROR:
            err = ESP_FAIL;
            /* falls through */
        case HTTP_EVENT_ON_FINISH:

            if (true == pouch_atomic_test_and_clear_bit(sync->flags, DOWNLINK_IN_PROGRESS))
            {
                ESP_LOGI(TAG, "Received downlink");
                pouch_downlink_finish();
            }
            return err;

        default:
            return err;
    }
}

/* On entry *buf_len is the buffer size. On success, *buf_len > 0 or *is_last is set */
static int get_data_from_pouch(uint8_t *buf, size_t *buf_len, bool *is_last)
{
    const size_t buf_size = *buf_len;

    while (true)
    {
        *buf_len = buf_size;
        enum pouch_result res = pouch_uplink_fill(buf, buf_len);
        if (POUCH_ERROR == res)
        {
            ESP_LOGE(TAG, "Error getting pouch data: %d", res);
            return -EINVAL;
        }

        if ((0 != *buf_len) || (POUCH_NO_MORE_DATA == res))
        {
            *is_last = (POUCH_NO_MORE_DATA == res);
            return 0;
        }

        int err = pouch_wait_for_queue(POUCH_MSEC(100));
        if (0 != err)
        {
            ESP_LOGE(TAG, "Failed to receive uplink blocks: %d", err);
            return err;
        }
    }
}

/* esp_http_client_write() returns 0 on timeout, even after writing part of the buffer */
static int write_all(esp_http_client_handle_t client, const char *buf, int len)
{
    int ret = esp_http_client_write(client, buf, len);
    if (ret == len)
    {
        return 0;
    }

    ESP_LOGE(TAG, "Wrote %d of %d bytes", ret, len);
    return (0 == ret) ? -ETIMEDOUT : client_errno(client);
}

static int pouch_http_client_uplink_payload_send(struct sync_context *sync,
                                                 esp_http_client_handle_t client)
{
    if (NULL == sync)
    {
        ESP_LOGE(TAG, "Sync context cannot be NULL");
        return -EINVAL;
    }

    int err = 0;
    size_t pouch_data_len = sizeof(sync->scratch);
    size_t payload_size = 0;
    bool is_last = false;
    char chunk_header[16];

    while (false == is_last)
    {
        pouch_data_len = sizeof(sync->scratch);
        err = get_data_from_pouch(sync->scratch, &pouch_data_len, &is_last);
        if (0 != err)
        {
            return err;
        }

        /* A zero-size chunk is the last-chunk and ends the body (RFC 9112 7.1) */
        if (0 == pouch_data_len)
        {
            break;
        }

        /* Write HEX_CHUNK_SIZE + CRLF to start chunk */
        int chunk_header_len =
            snprintf(chunk_header, sizeof(chunk_header), "%X\r\n", (int) pouch_data_len);
        if (0 > chunk_header_len)
        {
            ESP_LOGE(TAG, "Failed to format chunk size");
            return -EINVAL;
        }
        err = write_all(client, chunk_header, chunk_header_len);
        if (0 != err)
        {
            ESP_LOGE(TAG, "Failed to send chunk header: %d", err);
            return err;
        }

        err = write_all(client, (char *) sync->scratch, pouch_data_len);
        if (0 != err)
        {
            ESP_LOGE(TAG, "Failed to send data: %d", err);
            return err;
        }
        payload_size += pouch_data_len;

        /* Write CRLF to complete chunk */
        err = write_all(client, "\r\n", 2);
        if (0 != err)
        {
            ESP_LOGE(TAG, "Failed to send chunk footer: %d", err);
            return err;
        }
    }

    ESP_LOGD(TAG, "Uplink chunks sent: %zu bytes", payload_size);

    /* Write 0 block to finish chunk post */
    err = write_all(client, "0\r\n\r\n", 5);
    if (0 != err)
    {
        ESP_LOGE(TAG, "Failed to finish chunk post: %d", err);
        return err;
    }

    return 0;
}

static int send_pouch_uplink(struct sync_context *sync)
{
    int err = pouch_uplink_start();
    if (0 != err)
    {
        ESP_LOGE(TAG, "Failed to start uplink session");
        return err;
    }

    err = pouch_uplink_pouch_open();
    if (0 != err)
    {
        ESP_LOGE(TAG, "Failed to open uplink pouch: %d", err);
        return err;
    }

    sync->downlink_pos = 0;
    sync->event_cb = pouch_uplink_response_callback;

    err = init_request(sync, HTTP_PATH_POUCH, HTTP_METHOD_POST, NULL, 0);
    if (0 != err)
    {
        goto finish_and_return;
    }

    esp_err_t ret = esp_http_client_open(sync->client, -1);
    if (ESP_OK != ret)
    {
        ESP_LOGE(TAG, "Failed to open uplink: %s", esp_err_to_name(ret));
        err = client_errno(sync->client);
        goto finish_and_return;
    }

    err = pouch_http_client_uplink_payload_send(sync, sync->client);
    if (0 != err)
    {
        ESP_LOGE(TAG, "Failed to send payload: %d", err);
        goto finish_and_return;
    }

    ret = esp_http_client_perform(sync->client);
    if (ESP_OK != ret)
    {
        ESP_LOGE(TAG, "Failed to perform downlink: %s", esp_err_to_name(ret));
        err = client_errno(sync->client);
        goto finish_and_return;
    }

    int status_code = esp_http_client_get_status_code(sync->client);

    if (!IN_RANGE(status_code, 200, 299))
    {
        ESP_LOGE(TAG, "Sync failed: %d", status_code);
        err = -EIO;
        goto finish_and_return;
    }
    else
    {
        ESP_LOGI(TAG, "Sync successful: %d", status_code);
    }

    esp_http_client_close(sync->client);

    err = 0;

finish_and_return:
    pouch_uplink_pouch_close();

    return err;
}

void http_client_transport_init(struct mtls_credentials *mtls_creds)
{
    sync_context_init(&_sync_ctx, mtls_creds);
}

esp_err_t event_handler_proxy(esp_http_client_event_t *evt)
{
    if (NULL == evt->user_data)
    {
        ESP_LOGE(TAG, "Sync context cannot be NULL");
        return ESP_ERR_INVALID_ARG;
    }

    struct sync_context *sync = (struct sync_context *) evt->user_data;
    return sync->event_cb(evt);
}

esp_http_client_handle_t client_initialize(struct sync_context *sync)
{
    /* .client_key_pem is a very bad name for the esp_http_client_config_t. As long as a non-zero
     * length is passed to .client_key_len, a pointer to a DER formatted key may be passed to
     * .client_key_pem.
     * https://github.com/espressif/esp-idf/blob/v6.0.1/components/esp_http_client/esp_http_client.c#L956-L962
     *
     * The same is true for .client_cert_pem, but a union adds the .client_key_der member:
     * https://github.com/espressif/esp-idf/blob/v6.0.1/components/esp_http_client/include/esp_http_client.h#L196
     */
    assert(sync->mtls_creds->client_cert_der_len > 0);
    assert(sync->mtls_creds->client_key_der_len > 0);

    esp_http_client_config_t config = {
        .path = HTTP_PATH_POUCH,
        .host = CONFIG_POUCH_HTTP_GW_URI,
        .port = CONFIG_POUCH_HTTP_GW_PORT,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .event_handler = event_handler_proxy,
        .cert_pem = sync->mtls_creds->cert_pem,
        .cert_len = sync->mtls_creds->cert_pem_len,
        .common_name = sync->mtls_creds->cert_cn,
        .client_cert_der = sync->mtls_creds->client_cert_der,
        .client_cert_len = sync->mtls_creds->client_cert_der_len,
        .client_key_pem = sync->mtls_creds->client_key_der,
        .client_key_len = sync->mtls_creds->client_key_der_len,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .user_data = sync,
    };

    ESP_LOGI(TAG, "Initializing http client");
    return esp_http_client_init(&config);
}

int http_client_transport_sync(void)
{
    struct sync_context *sync = &_sync_ctx;

    if (NULL == sync->mtls_creds)
    {
        ESP_LOGE(TAG, "mTLS credentials not found; run HTTP transport init.");
        return -EINVAL;
    }

    if (true == pouch_atomic_test_and_set_bit(sync->flags, IN_USE_FLAG))
    {
        ESP_LOGW(TAG, "Sync already in progress, aborting.");
        return -EACCES;
    }

    if (NULL == sync->client)
    {
        sync->client = client_initialize(sync);
        if (NULL == sync->client)
        {
            ESP_LOGE(TAG, "Failed to initialize http client");
            pouch_atomic_clear_bit(sync->flags, IN_USE_FLAG);
            return -ENOENT;
        }
    }

    int err = fetch_server_cert(sync);
    if (0 != err)
    {
        ESP_LOGE(TAG, "Failed to download server certificate: %d", err);
        goto clear_and_return;
    }

    err = upload_pouch_cert(sync);
    if (0 != err)
    {
        ESP_LOGE(TAG, "Failed to upload Pouch certificate: %d", err);
        goto clear_and_return;
    }

    err = send_pouch_uplink(sync);
    if (0 != err)
    {
        ESP_LOGE(TAG, "Failed to send Pouch uplink: %d", err);
        goto clear_and_return;
    }

clear_and_return:
    pouch_atomic_clear_bit(sync->flags, IN_USE_FLAG);

    if (0 != err)
    {
        ESP_LOGI(TAG, "Freeing http client");
        esp_http_client_close(sync->client);
        esp_http_client_cleanup(sync->client);
        sync->client = NULL;

        pouch_uplink_finish();
    }
    return err;
}

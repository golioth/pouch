/*
 * Copyright (c) 2026 Golioth, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Pouch core functions used by the HTTP transport, replaced by
 * recording stubs.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <pouch/transport/certificate.h>
#include <pouch/transport/downlink.h>
#include <pouch/transport/uplink.h>

#include "stubs.h"

struct stubs stubs;

void stubs_reset(void)
{
    memset(&stubs, 0, sizeof(stubs));
}

int pouch_uplink_start(void)
{
    return 0;
}

int pouch_uplink_pouch_open(void)
{
    return 0;
}

int pouch_uplink_pouch_close(void)
{
    return 0;
}

int pouch_wait_for_queue(pouch_timeout_t timeout)
{
    return 0;
}

enum pouch_result pouch_uplink_fill(uint8_t *dst, size_t *dst_len)
{
    static const char uplink[] = "uplink";

    zassert_true(sizeof(uplink) - 1 <= *dst_len);

    memcpy(dst, uplink, sizeof(uplink) - 1);
    *dst_len = sizeof(uplink) - 1;

    return POUCH_NO_MORE_DATA;
}

void pouch_uplink_finish(void) {}

int pouch_downlink_start(void)
{
    stubs.downlink_starts++;
    if (stubs.downlink_open)
    {
        return -EALREADY;
    }
    stubs.downlink_open = true;
    return 0;
}

int pouch_downlink_push(const void *buf, size_t buf_len)
{
    zassert_true(stubs.downlink_open, "push without a started downlink");

    if (buf_len == 0)
    {
        stubs.empty_pushes++;
        return 0;
    }

    zassert_true(stubs.downlink_len + buf_len <= sizeof(stubs.downlink), "downlink too long");

    memcpy(&stubs.downlink[stubs.downlink_len], buf, buf_len);
    stubs.downlink_len += buf_len;

    return 0;
}

void pouch_downlink_finish(void)
{
    stubs.downlink_finishes++;
    stubs.downlink_open = false;
}

int pouch_server_certificate_set(const struct pouch_cert *cert)
{
    return 0;
}

int pouch_device_certificate_get(struct pouch_cert *out)
{
    return -ENOENT;
}

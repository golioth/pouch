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
K_SEM_DEFINE(downlink_fragment_received, 0, 1);

void stubs_reset(void)
{
    memset(&stubs, 0, sizeof(stubs));
    k_sem_reset(&downlink_fragment_received);
}

int pouch_uplink_start(void)
{
    return 0;
}

int pouch_uplink_pouch_open(void)
{
    stubs.pouch_opens++;
    return 0;
}

int pouch_uplink_pouch_close(void)
{
    stubs.pouch_closes++;
    return 0;
}

int pouch_wait_for_queue(pouch_timeout_t timeout)
{
    stubs.queue_waits++;
    return 0;
}

enum pouch_result pouch_uplink_fill(uint8_t *dst, size_t *dst_len)
{
    zassert_true(stubs.step < stubs.step_count, "fill called after the last step");

    const struct fill_step *step = &stubs.steps[stubs.step++];

    zassert_true(step->len <= *dst_len, "fill step larger than the buffer");

    memcpy(dst, stubs.uplink + stubs.uplink_off, step->len);
    stubs.uplink_off += step->len;
    *dst_len = step->len;

    return step->res;
}

int pouch_uplink_error(void)
{
    return 0;
}

void pouch_uplink_finish(void)
{
    stubs.uplink_finishes++;
}

int pouch_downlink_start(void)
{
    stubs.downlink_starts++;
    if (stubs.downlink_start_err)
    {
        return stubs.downlink_start_err;
    }

    stubs.downlink_open = true;
    return 0;
}

int pouch_downlink_push(const void *buf, size_t buf_len)
{
    stubs.downlink_pushes++;
    if (stubs.push_failed_at)
    {
        stubs.pushes_after_err++;
    }

    if (buf_len == 0)
    {
        return 0;
    }

    size_t end = stubs.downlink_len + buf_len;
    if (stubs.push_err && end >= stubs.push_err_at)
    {
        stubs.push_failed_at = end;
        return stubs.push_err;
    }

    zassert_true(end <= sizeof(stubs.downlink), "downlink too long");
    memcpy(&stubs.downlink[stubs.downlink_len], buf, buf_len);
    stubs.downlink_len = end;
    k_sem_give(&downlink_fragment_received);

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

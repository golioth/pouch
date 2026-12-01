/*
 * Copyright (c) 2026 Golioth, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pouch/transport/types.h>

/** Result of one pouch_uplink_fill() call */
struct fill_step
{
    size_t len;
    enum pouch_result res;
};

struct stubs
{
    /* pouch_uplink_fill() returns these steps in order, with data from uplink. */
    const struct fill_step *steps;
    size_t step_count;
    size_t step;
    const uint8_t *uplink;
    size_t uplink_off;

    int queue_waits;
    int pouch_opens;
    int pouch_closes;
    int uplink_finishes;
    int downlink_starts;
    int downlink_finishes;

    int downlink_start_err;
    int downlink_pushes;
    /* Reject the nonempty fragment that reaches push_err_at. */
    int push_err;
    size_t push_err_at;
    size_t push_failed_at;
    int pushes_after_err;
    bool downlink_open;
    uint8_t downlink[64];
    size_t downlink_len;
};

extern struct stubs stubs;
extern struct k_sem downlink_fragment_received;

void stubs_reset(void);

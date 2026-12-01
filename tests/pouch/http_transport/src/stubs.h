/*
 * Copyright (c) 2026 Golioth, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct stubs
{
    int downlink_starts;
    int downlink_finishes;
    int empty_pushes;
    bool downlink_open;
    uint8_t downlink[1024];
    size_t downlink_len;
};

extern struct stubs stubs;

void stubs_reset(void);

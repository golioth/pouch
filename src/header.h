/*
 * Copyright (c) 2025 Golioth, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "buf.h"
#include "cert.h"
#include "cddl/header_types.h"
/**
 * Allocate and encode a pouch header.
 */
struct pouch_buf *pouch_header_create(void);

/**
 * Free the header buffer from pouch_header_create.
 * If buf is not a header buffer from pouch_header_create, this function does nothing.
 */
void pouch_header_free(struct pouch_buf *buf);

/**
 * Parse an incoming pouch header.
 *
 * Note: This does not move the bufview offset, regardless of the outcome.
 *
 * @returns a positive value indicating the length of a successfully parsed header
 * @returns 0 if the header couldn't be parsed, but there's no clear error
 * @returns -ENOTSUP if the header format is unsupported.
 * @returns -EIO if the header is invalid.
 */
int pouch_parse_header(const struct pouch_bufview *v, struct pouch_header *header);

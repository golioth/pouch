/*
 * Copyright (c) 2025 Golioth, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "header.h"
#include "crypto.h"
#include "buf.h"
#include "saead/session.h"
#include "cddl/header_encode.h"
#include "cddl/header_decode.h"

#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <sys/types.h>

#include <zcbor_encode.h>
#include <zcbor_encode.h>

#define POUCH_HEADER_VERSION 1

// CBOR array start + version
#define POUCH_HEADER_OVERHEAD 2

#if defined(CONFIG_POUCH_ENCRYPTION_MOCK)

/* CBOR encryption_type + 32 byte string declaration. Assumes that the device ID max length is less
 * than 256 bytes.
 */
#define POUCH_HEADER_OVERHEAD_ENCRYPTION_NONE 3

#define POUCH_HEADER_MAX_LEN \
    (POUCH_HEADER_OVERHEAD + POUCH_HEADER_OVERHEAD_ENCRYPTION_NONE + POUCH_DEVICE_ID_MAX_LEN)
#elif defined(CONFIG_POUCH_ENCRYPTION_SAEAD)
#define POUCH_HEADER_MAX_LEN (16 + SESSION_ID_LEN + CERT_REF_SHORT_LEN)
#else
#error "Unsupported encryption type"
#endif

enum
{
    FLAG_HEADER_IN_USE,
    FLAG_COUNT,
};

POUCH_BUF_DEFINE(header, POUCH_HEADER_MAX_LEN);
static POUCH_ATOMIC_DEFINE(flags, FLAG_COUNT);

static int write_header(struct pouch_buf *buf, size_t maxlen)
{
    struct pouch_header header = {
        .version = POUCH_HEADER_VERSION,
    };

    int err = crypto_header_get(&header.encryption_info_m);
    if (err)
    {
        return err;
    }

    size_t len = 0;
    err = cbor_encode_pouch_header(buf_next(buf), maxlen, &header, &len);
    if (err)
    {
        return err;
    }

    buf_claim(buf, len);

    return 0;
}

struct pouch_buf *pouch_header_create(void)
{
    if (pouch_atomic_test_and_set_bit(flags, FLAG_HEADER_IN_USE))
    {
        return NULL;
    }

    buf_init(header);

    int err = write_header(header, POUCH_HEADER_MAX_LEN);
    if (err)
    {
        pouch_atomic_clear_bit(flags, FLAG_HEADER_IN_USE);
        return NULL;
    }

    return header;
}

void pouch_header_free(struct pouch_buf *buf)
{
    if (buf != header)
    {
        return;
    }

    pouch_atomic_clear_bit(flags, FLAG_HEADER_IN_USE);
}

int pouch_parse_header(const struct pouch_bufview *v, struct pouch_header *header)
{
    size_t available = pouch_bufview_available(v);
    size_t len = 0;
    int ret;

    if (available == 0)
    {
        return 0;
    }

    ret = cbor_decode_pouch_header(pouch_bufview_peek(v), available, header, &len);
    if (ret != ZCBOR_SUCCESS)
    {
        if (available >= POUCH_HEADER_MAX_LEN)
        {
            // We have enough of the buffer here to rule out this just being an incomplete header.
            // Something must be corrupted.
            return -EIO;
        }

        // We can't distinguish incomplete cbor from corrupted cbor. We'll report 0 as
        // "no header, but also no error", so the caller can try again later with more data.
        return 0;
    }

    if (header->version != POUCH_HEADER_VERSION)
    {
        return -ENOTSUP;
    }

    return len;
}

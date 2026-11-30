/*
 * Copyright (c) 2025 Golioth, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "pouch.h"
#include "header.h"
#include "entry.h"
#include "stream.h"
#include "crypto.h"
#include "block.h"
#include "downlink.h"

#include <errno.h>
#include <pouch/uplink.h>
#include <pouch/events.h>
#include <pouch/port.h>
#include <pouch/transport/uplink.h>

#include <stdlib.h>

enum flags
{
    /** Set by pouch_uplink_start(), cleared by pouch_uplink_finish(). */
    SESSION_ACTIVE,
    /** Set by pouch_uplink_pouch_open(), cleared by pouch_uplink_pouch_close(). */
    POUCH_ACTIVE,
    /** Pouch-scoped: reset on each pouch_uplink_pouch_open(). */
    POUCH_CLOSING,
    /** Pouch-scoped: reset on each pouch_uplink_pouch_open(). */
    POUCH_CLOSED,
    FLAG_COUNT,
};

POUCH_STATIC_ASSERT(FLAG_COUNT <= POUCH_ATOMIC_BITS,
                    "pouch_atomic_clear() covers only the first word of uplink.flags");

POUCH_THREAD_STACK_DEFINE(uplink_processing_stack, CONFIG_POUCH_UPLINK_PROCESSING_STACK_SIZE);

struct pouch_uplink
{
    POUCH_ATOMIC_DEFINE(flags, FLAG_COUNT);
    struct pouch_buf *header;
    pouch_atomic_t id;
    int error;

    struct
    {
        /** Blocks that are ready for processing */
        pouch_buf_queue_t queue;
        pouch_work_q_t work_queue;
        pouch_work_t work;
    } processing;
    struct
    {
        /** Blocks that are ready for transport */
        pouch_buf_queue_t queue;
        /** Buffer reader for the buffer currently being processed. */
        struct pouch_bufview reader;
        /** Semaphore to signal available blocks in the queue */
        pouch_sem_t has_queue_sem;
    } transport;
};

/** Single uplink session */
static struct pouch_uplink uplink;

static bool session_is_active(void)
{
    return pouch_atomic_test_bit(uplink.flags, SESSION_ACTIVE);
}

static bool pouch_is_open(void)
{
    return !pouch_atomic_test_bit(uplink.flags, POUCH_CLOSED);
}

static bool pouch_is_closing(void)
{
    return pouch_atomic_test_bit(uplink.flags, POUCH_CLOSING);
}

static void process_blocks(pouch_work_t *work)
{
    while (session_is_active() && pouch_is_open() && !buf_queue_is_empty(&uplink.processing.queue))
    {
        struct pouch_buf *encrypted = crypto_encrypt_block(buf_queue_get(&uplink.processing.queue));
        if (!encrypted)
        {
            continue;
        }

        buf_queue_submit(&uplink.transport.queue, encrypted);
    }

    if (pouch_is_closing() && !stream_is_open())
    {
        pouch_atomic_set_bit(uplink.flags, POUCH_CLOSED);
    }

    pouch_sem_give(&uplink.transport.has_queue_sem);
}

static void free_transport_reader(void)
{
    // Header shouldn't be freed:
    struct pouch_buf *buf = (struct pouch_buf *) uplink.transport.reader.buf;
    if (buf != NULL && buf != uplink.header)
    {
        block_free(buf);
    }

    pouch_bufview_clear(&uplink.transport.reader);
}

static void end_session(void)
{
    /*
     * Wait for any in-flight downlink decryption to finish before destroying
     * the crypto session: crypto_session_end() destroys the downlink PSA key,
     * which the async decrypt worker still needs.
     */
    pouch_downlink_flush();
    crypto_session_end();
    pouch_atomic_clear_bit(uplink.flags, SESSION_ACTIVE);
    pouch_event_emit(POUCH_EVENT_SESSION_END);
}

void uplink_enqueue(struct pouch_buf *block)
{
    buf_queue_submit(&uplink.processing.queue, block);
    pouch_work_submit_to_queue(&uplink.processing.work_queue, &uplink.processing.work);
}

int pouch_uplink_close(pouch_timeout_t timeout)
{
    if (pouch_atomic_test_and_set_bit(uplink.flags, POUCH_CLOSING))
    {
        return -EALREADY;
    }

    int err = entry_block_close(timeout);

    pouch_work_submit_to_queue(&uplink.processing.work_queue, &uplink.processing.work);

    return err;
}

void uplink_init(void)
{
    buf_queue_init(&uplink.processing.queue);
    buf_queue_init(&uplink.transport.queue);
    pouch_work_init(&uplink.processing.work, process_blocks);

    pouch_work_queue_init(&uplink.processing.work_queue);
    pouch_work_queue_start(&uplink.processing.work_queue,
                           uplink_processing_stack,
                           CONFIG_POUCH_UPLINK_PROCESSING_STACK_SIZE,
                           CONFIG_POUCH_UPLINK_PROCESSING_PRIORITY,
                           "uplink_workq");

    pouch_sem_init(&uplink.transport.has_queue_sem, 0, 1);
}

uint32_t uplink_session_id(void)
{
    return pouch_atomic_get_value(&uplink.id);
}

// emit uplink calls in event handler to ensure that they run in the pouch processing thread.
static void event_handler(enum pouch_event evt, void *ctx)
{
    if (evt != POUCH_EVENT_POUCH_OPEN)
    {
        return;
    }

    POUCH_TYPE_SECTION_FOREACH(pouch_uplink_handler_t, pouch_uplink_handler, handler)
    {
        if (handler != NULL)
        {
            (*handler)();
        }
    }

    pouch_uplink_close(POUCH_FOREVER);
}

POUCH_EVENT_HANDLER(event_handler, NULL);

// Transport API:

int pouch_uplink_start(void)
{
    int err;

    if (pouch_atomic_test_and_set_bit(uplink.flags, SESSION_ACTIVE))
    {
        return 0;
    }

    err = crypto_session_start();
    if (err)
    {
        pouch_atomic_clear_bit(uplink.flags, SESSION_ACTIVE);
        return err;
    }

    pouch_event_emit(POUCH_EVENT_SESSION_START);

    return 0;
}

int pouch_uplink_pouch_open(void)
{
    if (!session_is_active())
    {
        return -ENOTCONN;
    }

    if (pouch_atomic_test_and_set_bit(uplink.flags, POUCH_ACTIVE))
    {
        return -EALREADY;
    }

    pouch_atomic_clear_bit(uplink.flags, POUCH_CLOSING);
    pouch_atomic_clear_bit(uplink.flags, POUCH_CLOSED);

    int err = crypto_pouch_start();
    if (err)
    {
        pouch_atomic_clear_bit(uplink.flags, POUCH_ACTIVE);
        end_session();
        return err;
    }

    // Create the header, but don't push it to the queue until we have data to send:
    uplink.header = pouch_header_create();
    if (uplink.header == NULL)
    {
        pouch_atomic_clear_bit(uplink.flags, POUCH_ACTIVE);
        return -EIO;
    }

    // This will start out with the header, then move on to the enqueued blocks:
    pouch_bufview_init(&uplink.transport.reader, uplink.header);

    pouch_event_emit(POUCH_EVENT_POUCH_OPEN);

    // Process any pending blocks:
    if (!buf_queue_is_empty(&uplink.processing.queue))
    {
        pouch_work_submit_to_queue(&uplink.processing.work_queue, &uplink.processing.work);
    }

    return 0;
}

int pouch_wait_for_queue(pouch_timeout_t timeout)
{
    return pouch_sem_take(&uplink.transport.has_queue_sem, timeout);
}

enum pouch_result pouch_uplink_fill(uint8_t *dst, size_t *len)
{
    size_t maxlen = *len;
    *len = 0;

    if (!session_is_active())
    {
        return POUCH_ERROR;
    }

    if (uplink.transport.reader.buf == uplink.header)
    {
        // Need to read pouch is open before checking if the queue is empty, as the worker thread
        // could push the block, then close the pouch inbetween, which would make us discard
        // the pushed buffer.
        bool is_open = pouch_is_open();
        if (buf_queue_is_empty(&uplink.transport.queue))
        {
            // There's no data queued yet, so we won't send the header.
            // If the pouch closed before the header was sent, we just close it:
            return is_open ? POUCH_MORE_DATA : POUCH_NO_MORE_DATA;
        }
    }

    while (*len < maxlen)
    {
        if (!pouch_bufview_is_ready(&uplink.transport.reader))
        {
            struct pouch_buf *buf = buf_queue_get(&uplink.transport.queue);
            if (buf == NULL)
            {
                break;
            }

            pouch_bufview_init(&uplink.transport.reader, buf);
        }

        *len += pouch_bufview_memcpy(&uplink.transport.reader, &dst[*len], maxlen - *len);

        if (!pouch_bufview_available(&uplink.transport.reader))
        {
            free_transport_reader();
        }
    }

    if (pouch_is_open() || pouch_bufview_available(&uplink.transport.reader)
        || !buf_queue_is_empty(&uplink.transport.queue))
    {
        return POUCH_MORE_DATA;
    }

    return POUCH_NO_MORE_DATA;
}

int pouch_uplink_error(void)
{
    return uplink.error;
}

static void pouch_close_internal(void)
{
    // Free any remaining blocks, as they won't be valid in the next pouch:
    struct pouch_buf *buf;
    while ((buf = buf_queue_get(&uplink.transport.queue)))
    {
        block_free(buf);
    }

    free_transport_reader();
    pouch_header_free(uplink.header);
    uplink.header = NULL;

    pouch_atomic_clear_bit(uplink.flags, POUCH_ACTIVE);
}

int pouch_uplink_pouch_close(void)
{
    if (!pouch_atomic_test_bit(uplink.flags, POUCH_ACTIVE))
    {
        return -EALREADY;
    }

    pouch_close_internal();

    return 0;
}

void pouch_uplink_finish(void)
{
    // Force-close a still-open pouch so nothing leaks on an abnormal/error path:
    if (pouch_atomic_test_bit(uplink.flags, POUCH_ACTIVE))
    {
        pouch_close_internal();
    }

    pouch_atomic_inc(&uplink.id);
    if (pouch_atomic_clear(uplink.flags) & BIT(SESSION_ACTIVE))
    {
        /* Emit POUCH_EVENT_SESSION_END only after the transport has
         * declared the uplink session done, so subscribers (e.g. a
         * modem power manager) see the event after the bytes have
         * actually been pushed out and acknowledged by the transport
         * rather than at internal data-exhaustion time.
         */
        end_session();
    }
}

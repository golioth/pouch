/*
 * Copyright (c) 2015-2016, Intel Corporation.
 * Copyright (c) 2026 Golioth, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "errno.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <pouch/port.h>
#include "freertos_port_layer.h"
#include <stdint.h>
#include <string.h>

POUCH_LOG_REGISTER(esp_idf_port_layer, POUCH_LOG_LEVEL_DBG);

/*--------------------------------------------------
 * Atomic
 *------------------------------------------------*/

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "freertos/atomic.h"
#pragma GCC diagnostic pop

/*
 * The FreeRTOS atomic implementation uses uint32_t for the type. The pouch_atomic_t type matches
 * this by setting pouch_atomic_internalt_t to uint32_t in freertos_port_layer.h.
 *
 * The pouch_atomic_* API returns long for atomic values. For casting to work, the bit-width of
 * uint32_t must but be equal to the bit-width of long. This will likely only be true for 32-bit
 * processors. This compile-time assert assures these types are of equal size.
 */
POUCH_STATIC_ASSERT(sizeof(pouch_atomic_t) == sizeof(long),
                    "Pouch atomic port API requires sizeof(pouch_atomic_t) == sizeof(long)");

/* Internal helper macros */
#define FREERTOS_ATOMIC_MASK(bit) BIT((intptr_t) (bit) & (POUCH_ATOMIC_BITS - 1U))
#define FREERTOS_ATOMIC_ELEM(addr, bit) ((addr) + ((bit) / POUCH_ATOMIC_BITS))


long pouch_atomic_dec(pouch_atomic_t *target)
{
    return (long) Atomic_Decrement_u32(target);
}

long pouch_atomic_inc(pouch_atomic_t *target)
{
    return (long) Atomic_Increment_u32(target);
}

long pouch_atomic_get_value(const pouch_atomic_t *target)
{
    /* FreeRTOS lacks an atomic get function. However we can use the OR fuction with 0 so that no
     * bits are altered and return the original value.
     */
    return (long) Atomic_OR_u32((uint32_t volatile *) target, 0);
}

long pouch_atomic_clear(pouch_atomic_t *target)
{
    /* FreeRTOS lacks an atomic clear function. However, we can use the AND function with 0 to clear
     * all bits and return the original value.
     */
    return (long) Atomic_AND_u32(target, 0);
}

long pouch_atomic_set(pouch_atomic_t *target, long value)
{
    return (long) Atomic_SwapPointers_p32((void *volatile *) target, (void *) value);
}

void pouch_atomic_clear_bit(pouch_atomic_t *target, int bit)
{
    pouch_atomic_t *elem = FREERTOS_ATOMIC_ELEM(target, bit);
    pouch_atomic_t mask = FREERTOS_ATOMIC_MASK(bit);

    Atomic_AND_u32(elem, (uint32_t) (~mask));
}

void pouch_atomic_set_bit(pouch_atomic_t *target, int bit)
{
    pouch_atomic_t *elem = FREERTOS_ATOMIC_ELEM(target, bit);
    pouch_atomic_t mask = FREERTOS_ATOMIC_MASK(bit);

    Atomic_OR_u32(elem, (uint32_t) mask);
}

bool pouch_atomic_test_bit(const pouch_atomic_t *target, int bit)
{
    const pouch_atomic_t *elem = FREERTOS_ATOMIC_ELEM(target, bit);
    pouch_atomic_t mask = FREERTOS_ATOMIC_MASK(bit);

    /* FreeRTOS lacks an atomic test bit function. However we can use the OR fuction with 0 so that
     * no bits are altered, then test the original value againt the desired bit to return bool.
     */
    uint32_t original_val = Atomic_OR_u32((uint32_t volatile *) elem, 0);
    return (0 != (original_val & mask));
}

bool pouch_atomic_test_and_clear_bit(pouch_atomic_t *target, int bit)
{
    const pouch_atomic_t *elem = FREERTOS_ATOMIC_ELEM(target, bit);
    pouch_atomic_t mask = FREERTOS_ATOMIC_MASK(bit);

    /* FreeRTOS lacks an atomic clear bit function. However, we can use the AND function with a bit
     * mask to clear the desired bit, then test the original value against the desired bit to return
     * bool.
     */
    uint32_t original_val = Atomic_AND_u32((uint32_t volatile *) elem, ~mask);
    return (0 != (original_val & mask));
}

bool pouch_atomic_test_and_set_bit(pouch_atomic_t *target, int bit)
{
    const pouch_atomic_t *elem = FREERTOS_ATOMIC_ELEM(target, bit);
    pouch_atomic_t mask = FREERTOS_ATOMIC_MASK(bit);

    /* FreeRTOS lacks an atomic set bit function. However, we can use the OR function with a bit
     * mask to set the desired bit, then test the original value against the desired bit to return
     * bool.
     */
    uint32_t original_val = Atomic_OR_u32((uint32_t volatile *) elem, mask);
    return (0 != (original_val & mask));
}

/*--------------------------------------------------
 * Big Endian
 *------------------------------------------------*/

/**
 * Big Endian implementation based on:
 * https://github.com/zephyrproject-rtos/zephyr/blob/v4.3.0/include/zephyr/sys/byteorder.h
 */

uint16_t pouch_get_be16(const uint8_t src[2])
{
    return ((uint16_t) src[0] << 8) | src[1];
}

uint32_t pouch_get_be32(const uint8_t src[4])
{
    return ((uint32_t) pouch_get_be16(&src[0]) << 16) | pouch_get_be16(&src[2]);
}

uint64_t pouch_get_be64(const uint8_t src[8])
{
    return ((uint64_t) pouch_get_be32(&src[0]) << 32) | pouch_get_be32(&src[4]);
}

void pouch_put_be16(uint16_t val, uint8_t dst[2])
{
    dst[0] = val >> 8;
    dst[1] = val;
}

/*------------------------------------------------
 * Time
 *------------------------------------------------*/

/* Rounded up, so that any non-zero time is at least one tick */
static uint64_t ms_to_ticks(int32_t ms)
{
    return DIV_ROUND_UP((uint64_t) ms * configTICK_RATE_HZ, 1000);
}

TickType_t pouch_timeout_to_freertos_ticks(int32_t pouch_timeout)
{
    if (pouch_timeout < 0)
    {
        return portMAX_DELAY;
    }

    if (0 == pouch_timeout)
    {
        return 0;
    }

    /* A wait of N ticks ends at the Nth tick interrupt, so the first tick may be almost over */
    return (TickType_t) ms_to_ticks(pouch_timeout) + 1;
}

/*
 * Timepoints are 64-bit tick counts, timeouts are milliseconds. As in Zephyr, UINT64_MAX is the
 * timepoint of POUCH_FOREVER and 0 the timepoint of POUCH_NO_WAIT.
 */
#define TIMEPOINT_FOREVER UINT64_MAX

POUCH_STATIC_ASSERT(sizeof(TickType_t) == sizeof(uint32_t), "64-bit tick count needs 32-bit ticks");

static uint64_t tick_count_64(void)
{
    TimeOut_t now;

    /* Reads the tick count and its overflow count together */
    vTaskSetTimeOutState(&now);

    return ((uint64_t) (uint32_t) now.xOverflowCount << 32) | now.xTimeOnEntering;
}

uint64_t pouch_freertos_timepoint_calc(uint64_t now, int32_t timeout)
{
    if (timeout < 0)
    {
        return TIMEPOINT_FOREVER;
    }

    if (0 == timeout)
    {
        return 0;
    }

    return now + pouch_timeout_to_freertos_ticks(timeout);
}

int32_t pouch_freertos_timepoint_timeout(uint64_t tp, uint64_t now)
{
    if (TIMEPOINT_FOREVER == tp)
    {
        return POUCH_FOREVER;
    }

    if (tp <= now)
    {
        return POUCH_NO_WAIT;
    }

    uint64_t ms = DIV_ROUND_UP((tp - now) * 1000, configTICK_RATE_HZ);
    return (ms > INT32_MAX) ? INT32_MAX : (int32_t) ms;
}

pouch_timepoint_t pouch_timepoint_get(pouch_timeout_t timeout)
{
    return pouch_freertos_timepoint_calc(tick_count_64(), timeout);
}

pouch_timeout_t pouch_timepoint_timeout(pouch_timepoint_t tp)
{
    return pouch_freertos_timepoint_timeout(tp, tick_count_64());
}

/*--------------------------------------------------
 * Linked List
 *------------------------------------------------*/

#include "freertos/list.h"

void pouch_slist_init(pouch_slist_t *list)
{
    vListInitialise(list);
}

void pouch_slist_node_init(pouch_slist_node_t *node)
{
    vListInitialiseItem(node);
}

void pouch_slist_append(pouch_slist_t *list, pouch_slist_node_t *node)
{
    vListInsertEnd(list, node);
}

static pouch_slist_node_t *get_head_node(pouch_slist_t *list)
{
    /* vListInitialise() adds an end of list marker. We must check for an empty list before
     * fetching the head pointer or else we will get a pointer to the end marker. */
    if (pdTRUE == listLIST_IS_EMPTY(list))
    {
        return NULL;
    }

    return listGET_HEAD_ENTRY(list);
}

pouch_slist_node_t *pouch_slist_get(pouch_slist_t *list)
{
    pouch_slist_node_t *head = get_head_node(list);

    if (NULL != head)
    {
        uxListRemove(head);
    }

    return head;
}

pouch_slist_node_t *pouch_slist_peek_head(pouch_slist_t *list)
{
    return get_head_node(list);
}

/*--------------------------------------------------
 * Message Queue
 *------------------------------------------------*/

#include "freertos/queue.h"

void pouch_msgq_init(pouch_msgq_t *msgq,
                     uint8_t *msgq_buffer,
                     size_t msgq_buffer_size,
                     size_t msg_size)
{
    msgq->xQueue =
        xQueueCreateStatic(msgq_buffer_size / msg_size, msg_size, msgq_buffer, &msgq->xStaticQueue);
}

int pouch_msgq_put(pouch_msgq_t *msgq, const void *data, pouch_timeout_t timeout)
{
    bool result = xQueueSend(msgq->xQueue, data, pouch_timeout_to_freertos_ticks(timeout));

    return (pdPASS == result) ? 0 : -EAGAIN;
}

int pouch_msgq_get(pouch_msgq_t *msgq, void *buf, pouch_timeout_t timeout)
{
    bool result = xQueueReceive(msgq->xQueue, buf, pouch_timeout_to_freertos_ticks(timeout));

    return (pdPASS == result) ? 0 : -ENOMSG;
}

/*--------------------------------------------------
 * Miscellaneous
 *------------------------------------------------*/

void pouch_yield(void)
{
    taskYIELD();
}

/*--------------------------------------------------
 * Mutex
 *------------------------------------------------*/

/* Note: the underlying pouch_mutex_internal_t is defined in
 * /port/freertos/freertos_port_layer.h
 */

void pouch_mutex_init(pouch_mutex_t *mutex)
{
    *mutex = xSemaphoreCreateRecursiveMutex();
}

bool pouch_mutex_lock(pouch_mutex_t *mutex, pouch_timeout_t timeout)
{
    return xSemaphoreTakeRecursive(*mutex, pouch_timeout_to_freertos_ticks(timeout));
}

bool pouch_mutex_unlock(pouch_mutex_t *mutex)
{
    return xSemaphoreGiveRecursive(*mutex);
}

/*--------------------------------------------------
 * Semaphore
 *------------------------------------------------*/

int pouch_sem_init(pouch_sem_t *sem, unsigned int initial_count, unsigned int limit)
{
    sem->handle = xSemaphoreCreateCountingStatic(limit, initial_count, &sem->buf);
    configASSERT(sem->handle != NULL);
    return 0;
}

int pouch_sem_take(pouch_sem_t *sem, pouch_timeout_t timeout)
{
    bool success = xSemaphoreTake(sem->handle, pouch_timeout_to_freertos_ticks(timeout));
    return (pdTRUE == success) ? 0 : -EBUSY;
}

void pouch_sem_give(pouch_sem_t *sem)
{
    xSemaphoreGive(sem->handle);
}

void pouch_sem_reset(pouch_sem_t *sem)
{
    int success = 0;

    while (success == 0)
    {
        success = pouch_sem_take(sem, POUCH_NO_WAIT);
    }
}

/*--------------------------------------------------
 * Work Queue
 *------------------------------------------------*/

static void work_q_handler_proxy(void *param)
{
    pouch_work_t *work;
    pouch_work_q_t *q = (pouch_work_q_t *) param;

    while (true)
    {
        if (pdTRUE == xQueueReceive(q->items, &work, portMAX_DELAY))
        {
            /* Clear flag immediately; then handler can re-queue work if it wants */
            pouch_atomic_clear_bit(work->flags, POUCH_FREERTOS_WORK_FLAG_QUEUED);

            if (work && work->handler)
            {
                work->handler(work);
            }

            pouch_yield();
        }
    }
}

void pouch_work_init(pouch_work_t *work, pouch_work_handler_t handler)
{
    pouch_atomic_clear(work->flags);
    work->handler = handler;
}

void pouch_work_queue_init(pouch_work_q_t *queue)
{
    queue->items = xQueueCreateStatic(sizeof(queue->priv_storage) / sizeof(pouch_work_t *),
                                      sizeof(pouch_work_t *),
                                      queue->priv_storage,
                                      &queue->priv_static_queue);

    configASSERT(NULL != queue->items);
}

void pouch_work_queue_start(pouch_work_q_t *queue,
                            void *stack,
                            size_t stack_size,
                            int prio,
                            char *name)
{
    queue->handle = xTaskCreateStatic(work_q_handler_proxy,
                                      name,
                                      stack_size / sizeof(StackType_t),
                                      queue,
                                      prio,
                                      stack,
                                      &queue->priv_task_buf);

    configASSERT(queue->handle != NULL);
}

int pouch_work_submit_to_queue(pouch_work_q_t *queue, pouch_work_t *work)
{
    if (true == pouch_atomic_test_and_set_bit(work->flags, POUCH_FREERTOS_WORK_FLAG_QUEUED))
    {
        /* Work already in queue */
        return 0;
    }

    if (xQueueSend(queue->items, &work, 0) == pdTRUE)
    {
        /* Work  added to queue */
        return 0;
    }

    /* Failed to add work to queue */
    /* Clear pending bit that was set earlier in this function */
    pouch_atomic_clear_bit(work->flags, POUCH_FREERTOS_WORK_FLAG_QUEUED);
    return -ENOMEM;
}

struct work_flush_sync
{
    pouch_work_t work;
    pouch_sem_t sem;
};

static void work_flush_sentinel_handler(pouch_work_t *work)
{
    struct work_flush_sync *sync = CONTAINER_OF(work, struct work_flush_sync, work);

    pouch_sem_give(&sync->sem);
}

void pouch_work_queue_flush(pouch_work_q_t *queue)
{
    struct work_flush_sync sync;

    pouch_work_init(&sync.work, work_flush_sentinel_handler);
    pouch_sem_init(&sync.sem, 0, 1);

    if (0 == pouch_work_submit_to_queue(queue, &sync.work))
    {
        pouch_sem_take(&sync.sem, POUCH_FOREVER);
    }
}

/*--------------------------------------------------
 * Delayable Work
 *------------------------------------------------*/

#if defined(CONFIG_POUCH_DELAYABLE_WORK)

static StackType_t dwork_stack[CONFIG_POUCH_DELAYABLE_WORK_STACK_SIZE / sizeof(StackType_t)];
static StaticTask_t dwork_task_buf;
static TaskHandle_t dwork_task_handle;
static QueueHandle_t dwork_queue;
static StaticQueue_t dwork_queue_buf;
static uint8_t
    dwork_queue_storage[CONFIG_POUCH_DELAYABLE_WORK_Q_SIZE * sizeof(pouch_work_delayable_t *)];

/*
 * Guards the flags and the deadline of every delayable work item. It is held while timer commands
 * are sent, so they reach the timer task in the order of the state changes.
 */
static SemaphoreHandle_t dwork_mutex;
static StaticSemaphore_t dwork_mutex_buf;

/* Waiting in dwork_queue to run */
#define DWORK_QUEUED BIT(0)
/* Waiting for its delay to end */
#define DWORK_DELAYED BIT(1)
/* dwork_queue holds an entry for the work that the work thread has not read yet */
#define DWORK_IN_QUEUE BIT(2)

static void dwork_lock(void)
{
    xSemaphoreTake(dwork_mutex, portMAX_DELAY);
}

static void dwork_unlock(void)
{
    xSemaphoreGive(dwork_mutex);
}

/* The functions below are called with dwork_mutex held */

static bool dwork_delay_ended(const pouch_work_delayable_t *dwork)
{
    return (0 != (dwork->flags & DWORK_DELAYED)) && (tick_count_64() >= dwork->deadline);
}

static int dwork_submit(pouch_work_delayable_t *dwork)
{
    if (0 != (dwork->flags & DWORK_QUEUED))
    {
        return 0;
    }

    if (0 == (dwork->flags & DWORK_IN_QUEUE))
    {
        if (xQueueSend(dwork_queue, &dwork, 0) != pdTRUE)
        {
            return -ENOMEM;
        }

        dwork->flags |= DWORK_IN_QUEUE;
    }

    dwork->flags |= DWORK_QUEUED;
    return 0;
}

/* Work whose delay has ended is queued, even if the timer task has yet to report the expiry */
static void dwork_expire(pouch_work_delayable_t *dwork)
{
    if (dwork_delay_ended(dwork) && (0 == dwork_submit(dwork)))
    {
        dwork->flags &= ~DWORK_DELAYED;
    }
}

static void dwork_unschedule(pouch_work_delayable_t *dwork)
{
    if (0 != (dwork->flags & DWORK_DELAYED))
    {
        dwork->flags &= ~DWORK_DELAYED;

        if (TIMEPOINT_FOREVER != dwork->deadline)
        {
            xTimerStop(dwork->timer, portMAX_DELAY);
        }
    }
}

static int dwork_schedule(pouch_work_delayable_t *dwork, pouch_timeout_t delay)
{
    if (POUCH_NO_WAIT == delay)
    {
        return dwork_submit(dwork);
    }

    /* As in Zephyr, work delayed forever stays pending until rescheduled or cancelled */
    if (POUCH_FOREVER == delay)
    {
        dwork->deadline = TIMEPOINT_FOREVER;
        dwork->flags |= DWORK_DELAYED;
        return 0;
    }

    TickType_t ticks = pouch_timeout_to_freertos_ticks(delay);

    /* Taken before the timer is started, so the timer never expires before the deadline */
    dwork->deadline = tick_count_64() + ticks;
    dwork->flags |= DWORK_DELAYED;

    xTimerChangePeriod(dwork->timer, ticks, portMAX_DELAY);
    xTimerStart(dwork->timer, portMAX_DELAY);
    return 0;
}

static void dwork_task_fn(void *param)
{
    pouch_work_delayable_t *dwork;

    while (true)
    {
        if ((pdTRUE == xQueueReceive(dwork_queue, &dwork, portMAX_DELAY)) && (NULL != dwork))
        {
            bool run = false;

            dwork_lock();

            /* An entry is only a hint: the timer may have been stopped or restarted since it
             * expired, or the work cancelled */
            dwork->flags &= ~DWORK_IN_QUEUE;

            pouch_work_delayable_handler_t handler = dwork->handler;

            if (0 != (dwork->flags & DWORK_QUEUED))
            {
                dwork->flags &= ~DWORK_QUEUED;
                run = true;
            }

            if (dwork_delay_ended(dwork))
            {
                dwork->flags &= ~DWORK_DELAYED;
                run = true;
            }

            dwork_unlock();

            if (run && (NULL != handler))
            {
                handler(dwork);
            }
        }
    }
}

static void dwork_queue_init(void)
{
    if (NULL != dwork_task_handle)
    {
        return;
    }

    dwork_mutex = xSemaphoreCreateMutexStatic(&dwork_mutex_buf);
    configASSERT(NULL != dwork_mutex);

    dwork_queue = xQueueCreateStatic(CONFIG_POUCH_DELAYABLE_WORK_Q_SIZE,
                                     sizeof(pouch_work_delayable_t *),
                                     dwork_queue_storage,
                                     &dwork_queue_buf);
    configASSERT(NULL != dwork_queue);

    dwork_task_handle =
        xTaskCreateStatic(dwork_task_fn,
                          "pouch_dwork",
                          CONFIG_POUCH_DELAYABLE_WORK_STACK_SIZE / sizeof(StackType_t),
                          NULL,
                          CONFIG_POUCH_DELAYABLE_WORK_PRIORITY,
                          dwork_stack,
                          &dwork_task_buf);
    configASSERT(NULL != dwork_task_handle);
}

/* Runs in the timer task, which must not block on dwork_mutex, so the work thread checks the
 * expiry against the state of the work */
static void delayable_work_timer_cb(TimerHandle_t timer)
{
    pouch_work_delayable_t *dwork = (pouch_work_delayable_t *) pvTimerGetTimerID(timer);

    if (xQueueSend(dwork_queue, &dwork, 0) != pdTRUE)
    {
        POUCH_LOG_ERR("Delayable work queue full; work stays delayed until scheduled again");
    }
}

void pouch_work_delayable_init(pouch_work_delayable_t *dwork,
                               pouch_work_delayable_handler_t handler)
{
    dwork_queue_init();

    dwork_lock();

    if (dwork->timer != NULL)
    {
        /* Already initialized, stop and reuse it */
        xTimerStop(dwork->timer, portMAX_DELAY);
        dwork->flags &= DWORK_IN_QUEUE;
    }
    else
    {
        dwork->timer = xTimerCreateStatic("pouch_dwork",
                                          1,       /* dummy period, changed on schedule */
                                          pdFALSE, /* one-shot */
                                          dwork,   /* timer ID = dwork pointer */
                                          delayable_work_timer_cb,
                                          &dwork->timer_buf);
        configASSERT(NULL != dwork->timer);
        dwork->flags = 0;
    }

    dwork->handler = handler;

    dwork_unlock();
}

int pouch_work_schedule(pouch_work_delayable_t *dwork, pouch_timeout_t delay)
{
    int ret = 0;

    dwork_lock();
    dwork_expire(dwork);

    /* Already queued or delayed work is left alone */
    if (0 == (dwork->flags & (DWORK_QUEUED | DWORK_DELAYED)))
    {
        ret = dwork_schedule(dwork, delay);
    }

    dwork_unlock();
    return ret;
}

int pouch_work_reschedule(pouch_work_delayable_t *dwork, pouch_timeout_t delay)
{
    dwork_lock();
    dwork_expire(dwork);
    dwork_unschedule(dwork);

    int ret = dwork_schedule(dwork, delay);

    dwork_unlock();
    return ret;
}

/*
 * The work thread may still read dwork for an entry left in dwork_queue, and the timer task for a
 * stop or an expiry it has yet to handle, so dwork must stay allocated after it is cancelled.
 */
void pouch_work_cancel_delayable(pouch_work_delayable_t *dwork)
{
    dwork_lock();
    dwork_unschedule(dwork);
    dwork->flags &= DWORK_IN_QUEUE;
    dwork_unlock();
}

#endif /* CONFIG_POUCH_DELAYABLE_WORK */

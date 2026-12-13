/*
 * Copyright (c) 2026 Golioth, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "freertos/FreeRTOS.h"
#include <pouch/port.h>
#include <stdint.h>

/*--------------------------------------------------
 * Atomic
 *------------------------------------------------*/

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "freertos/atomic.h"
#pragma GCC diagnostic pop

typedef uint32_t pouch_atomic_internal_t;

/* Forward declaration (used in Work Queue section) prevents circular dependency */
/* This must match what's in port.h */
typedef pouch_atomic_internal_t pouch_atomic_t;

/*--------------------------------------------------
 * Linked List
 *------------------------------------------------*/

#include "freertos/list.h"

typedef List_t pouch_slist_internal_t;

typedef ListItem_t pouch_slist_node_internal_t;

/*--------------------------------------------------
 * Message Queue
 *------------------------------------------------*/

struct freertos_msgq_ctx
{
    QueueHandle_t xQueue;
    StaticQueue_t xStaticQueue;
};

typedef struct freertos_msgq_ctx pouch_msgq_internal_t;

/*--------------------------------------------------
 * Mutex
 *------------------------------------------------*/

#include "freertos/semphr.h"

typedef SemaphoreHandle_t pouch_mutex_internal_t;

#define POUCH_MUTEX_DEFINE_INTERNAL(name)                                  \
    SemaphoreHandle_t name = NULL;                                         \
    StaticSemaphore_t xMutexBuffer_##name;                                 \
                                                                           \
    static void static_mutex_init_##name(void)                             \
    {                                                                      \
        name = xSemaphoreCreateRecursiveMutexStatic(&xMutexBuffer_##name); \
        configASSERT(name != NULL);                                        \
    }                                                                      \
    POUCH_APPLICATION_STARTUP_HOOK(static_mutex_init_##name)

/*--------------------------------------------------
 * Semaphore
 *------------------------------------------------*/

struct freertos_sem
{
    SemaphoreHandle_t handle;
    StaticSemaphore_t buf;
};

typedef struct freertos_sem pouch_sem_internal_t;

#define POUCH_SEM_DEFINE_INTERNAL(name, initial_count, count_limit) \
    pouch_sem_t name;                                               \
    static void static_semaphore_init_##name(void)                  \
    {                                                               \
        pouch_sem_init(&name, initial_count, count_limit);          \
    }                                                               \
    POUCH_APPLICATION_STARTUP_HOOK(static_semaphore_init_##name)

/*------------------------------------------------
 * Time
 *------------------------------------------------*/

TickType_t pouch_timeout_to_freertos_ticks(int32_t pouch_timeout);

/* pouch_timepoint_get() and pouch_timepoint_timeout() for a given tick count */
uint64_t pouch_freertos_timepoint_calc(uint64_t now, int32_t timeout);
int32_t pouch_freertos_timepoint_timeout(uint64_t tp, uint64_t now);

/*--------------------------------------------------
 * Work Queue
 *------------------------------------------------*/

/* Flag bits of a work item */
enum pouch_freertos_work_flag
{
    POUCH_FREERTOS_WORK_FLAG_QUEUED,
    POUCH_FREERTOS_WORK_FLAG_COUNT,
};

typedef struct pouch_freertos_work_q pouch_work_q_internal_t;
typedef struct pouch_freertos_work pouch_work_internal_t;

/* Forward declarations to avoid circular dependencies. These must match port.h */
typedef pouch_work_internal_t pouch_work_t;
typedef pouch_work_q_internal_t pouch_work_q_t;
typedef void (*pouch_work_handler_t)(pouch_work_t *work);

struct pouch_freertos_work_q
{
    TaskHandle_t handle;
    StaticTask_t priv_task_buf;

    QueueHandle_t items;
    StaticQueue_t priv_static_queue;
    uint8_t priv_storage[CONFIG_POUCH_FREERTOS_WORK_Q_SIZE * sizeof(pouch_work_t *)];
};

struct pouch_freertos_work
{
    POUCH_ATOMIC_DEFINE(flags, POUCH_FREERTOS_WORK_FLAG_COUNT);
    pouch_work_handler_t handler;
};

#define POUCH_THREAD_STACK_DEFINE_INTERNAL(name, size) \
    StackType_t name[DIV_ROUND_UP(size, sizeof(StackType_t))]

/*--------------------------------------------------
 * Delayable Work
 *------------------------------------------------*/

#include "freertos/timers.h"

typedef struct pouch_freertos_work_delayable pouch_work_delayable_internal_t;

/* Forward declaration to avoid circular dependency */
typedef pouch_work_delayable_internal_t pouch_work_delayable_t;
typedef void (*pouch_work_delayable_handler_t)(pouch_work_delayable_t *dwork);

struct pouch_freertos_work_delayable
{
    /* Tick count at which the delay ends, UINT64_MAX if never; valid while delayed */
    uint64_t deadline;
    pouch_work_delayable_handler_t handler;
    TimerHandle_t timer;
    StaticTimer_t timer_buf;
    uint32_t flags;
};

/*
 * Copyright (c) 2026 Golioth, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "unity.h"
#include "pouch/port.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/timers.h>

struct test_dwork_ctx
{
    pouch_work_delayable_t dwork;
    volatile int call_count;
};

static void test_dwork_handler(pouch_work_delayable_t *dwork)
{
    struct test_dwork_ctx *ctx = CONTAINER_OF(dwork, struct test_dwork_ctx, dwork);
    ctx->call_count++;
}

void test_delayable_work_init(void)
{
    static struct test_dwork_ctx ctx = {.call_count = 0};

    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    /* Init should not invoke the handler */
    TEST_ASSERT_EQUAL_INT(0, ctx.call_count);
}

void test_delayable_work_schedule_no_wait(void)
{
    static struct test_dwork_ctx ctx = {.call_count = 0};

    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    int ret = pouch_work_schedule(&ctx.dwork, POUCH_NO_WAIT);
    TEST_ASSERT_EQUAL_INT(0, ret);

    /* Give the timer service task time to process */
    vTaskDelay(pdMS_TO_TICKS(10));

    TEST_ASSERT_EQUAL_INT(1, ctx.call_count);
}

void test_delayable_work_schedule_delayed(void)
{
    static struct test_dwork_ctx ctx = {.call_count = 0};

    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    int ret = pouch_work_schedule(&ctx.dwork, POUCH_MSEC(50));
    TEST_ASSERT_EQUAL_INT(0, ret);

    /* Should not have fired yet */
    vTaskDelay(pdMS_TO_TICKS(10));
    TEST_ASSERT_EQUAL_INT(0, ctx.call_count);

    /* Wait for it to fire */
    vTaskDelay(pdMS_TO_TICKS(80));
    TEST_ASSERT_EQUAL_INT(1, ctx.call_count);
}

void test_delayable_work_reschedule(void)
{
    static struct test_dwork_ctx ctx = {.call_count = 0};

    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    /* Schedule with a long delay */
    int ret = pouch_work_schedule(&ctx.dwork, POUCH_MSEC(500));
    TEST_ASSERT_EQUAL_INT(0, ret);

    /* Reschedule with no wait - should cancel the long delay and fire immediately */
    ret = pouch_work_reschedule(&ctx.dwork, POUCH_NO_WAIT);
    TEST_ASSERT_EQUAL_INT(0, ret);

    vTaskDelay(pdMS_TO_TICKS(10));
    TEST_ASSERT_EQUAL_INT(1, ctx.call_count);
}

void test_delayable_work_cancel(void)
{
    static struct test_dwork_ctx ctx = {.call_count = 0};

    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    int ret = pouch_work_schedule(&ctx.dwork, POUCH_MSEC(30));
    TEST_ASSERT_EQUAL_INT(0, ret);

    /* Cancel before it fires */
    pouch_work_cancel_delayable(&ctx.dwork);

    /* Sleep past the original delay */
    vTaskDelay(pdMS_TO_TICKS(60));
    TEST_ASSERT_EQUAL_INT(0, ctx.call_count);
}

void test_delayable_work_schedule_multiple(void)
{
    static struct test_dwork_ctx ctx = {.call_count = 0};

    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    /* Schedule twice before it fires */
    int ret = pouch_work_schedule(&ctx.dwork, POUCH_MSEC(30));
    TEST_ASSERT_EQUAL_INT(0, ret);

    ret = pouch_work_schedule(&ctx.dwork, POUCH_MSEC(30));
    TEST_ASSERT_EQUAL_INT(0, ret);

    /* Wait for it to fire */
    vTaskDelay(pdMS_TO_TICKS(60));
    TEST_ASSERT_EQUAL_INT(1, ctx.call_count);
}

void test_delayable_work_reinit(void)
{
    struct test_dwork_ctx ctx = {.call_count = 0};

    /* First init + schedule + fire */
    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);
    int ret = pouch_work_schedule(&ctx.dwork, POUCH_MSEC(20));
    TEST_ASSERT_EQUAL_INT(0, ret);
    vTaskDelay(pdMS_TO_TICKS(50));
    TEST_ASSERT_EQUAL_INT(1, ctx.call_count);

    /* Re-init on the same work item (must not orphan the old timer) */
    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    /* Schedule again — if the timer was orphaned, the daemon's list is
     * corrupted and this may crash or fail to fire. */
    ret = pouch_work_schedule(&ctx.dwork, POUCH_MSEC(20));
    TEST_ASSERT_EQUAL_INT(0, ret);
    vTaskDelay(pdMS_TO_TICKS(50));
    TEST_ASSERT_EQUAL_INT(2, ctx.call_count);
}

void test_delayable_work_schedule_long(void)
{
    static struct test_dwork_ctx ctx = {.call_count = 0};

    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    /* About 12 hours: ms * Hz does not fit in 32 bits at 100 Hz and above */
    int ret = pouch_work_schedule(&ctx.dwork, POUCH_MSEC(42949673));
    TEST_ASSERT_EQUAL_INT(0, ret);

    vTaskDelay(pdMS_TO_TICKS(100));
    TEST_ASSERT_EQUAL_INT(0, ctx.call_count);

    pouch_work_cancel_delayable(&ctx.dwork);
}

void test_delayable_work_schedule_keeps_pending(void)
{
    static struct test_dwork_ctx ctx = {.call_count = 0};

    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_MSEC(20)));
    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_MSEC(500)));

    vTaskDelay(pdMS_TO_TICKS(100));
    TEST_ASSERT_EQUAL_INT(1, ctx.call_count);

    pouch_work_cancel_delayable(&ctx.dwork);
}

void test_delayable_work_schedule_forever(void)
{
    static struct test_dwork_ctx ctx = {.call_count = 0};

    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_FOREVER));
    /* No timer may be armed; the timer task applies commands only when it runs */
    vTaskDelay(pdMS_TO_TICKS(10));
    TEST_ASSERT_FALSE(xTimerIsTimerActive(ctx.dwork.timer));

    /* Still pending, so scheduling again does not change it */
    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_MSEC(20)));
    vTaskDelay(pdMS_TO_TICKS(60));
    TEST_ASSERT_EQUAL_INT(0, ctx.call_count);

    TEST_ASSERT_EQUAL_INT(0, pouch_work_reschedule(&ctx.dwork, POUCH_MSEC(20)));
    vTaskDelay(pdMS_TO_TICKS(60));
    TEST_ASSERT_EQUAL_INT(1, ctx.call_count);
}

void test_delayable_work_reschedule_forever(void)
{
    static struct test_dwork_ctx ctx = {.call_count = 0};

    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_MSEC(20)));
    TEST_ASSERT_EQUAL_INT(0, pouch_work_reschedule(&ctx.dwork, POUCH_FOREVER));
    /* No timer may be armed; the timer task applies commands only when it runs */
    vTaskDelay(pdMS_TO_TICKS(10));
    TEST_ASSERT_FALSE(xTimerIsTimerActive(ctx.dwork.timer));

    vTaskDelay(pdMS_TO_TICKS(60));
    TEST_ASSERT_EQUAL_INT(0, ctx.call_count);
}

void test_delayable_work_cancel_forever(void)
{
    static struct test_dwork_ctx ctx = {.call_count = 0};

    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_FOREVER));
    pouch_work_cancel_delayable(&ctx.dwork);

    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_MSEC(20)));
    vTaskDelay(pdMS_TO_TICKS(60));
    TEST_ASSERT_EQUAL_INT(1, ctx.call_count);
}

static void test_dwork_slow_handler(pouch_work_delayable_t *dwork)
{
    struct test_dwork_ctx *ctx = CONTAINER_OF(dwork, struct test_dwork_ctx, dwork);
    ctx->call_count++;
    vTaskDelay(pdMS_TO_TICKS(100));
}

/* Fires the timer now, like a late expiry; the delay it was armed with is lost */
static void test_dwork_stale_expiry(struct test_dwork_ctx *ctx)
{
    TEST_ASSERT_EQUAL(pdPASS, xTimerChangePeriod(ctx->dwork.timer, 1, portMAX_DELAY));
    vTaskDelay(pdMS_TO_TICKS(30));
}

void test_delayable_work_stale_expiry_after_reschedule(void)
{
    static struct test_dwork_ctx ctx = {.call_count = 0};

    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_MSEC(20)));
    TEST_ASSERT_EQUAL_INT(0, pouch_work_reschedule(&ctx.dwork, POUCH_SECONDS(10)));
    test_dwork_stale_expiry(&ctx);
    TEST_ASSERT_EQUAL_INT(0, ctx.call_count);

    /* Still pending, so scheduling again does not change it */
    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_MSEC(20)));
    vTaskDelay(pdMS_TO_TICKS(100));
    TEST_ASSERT_EQUAL_INT(0, ctx.call_count);

    TEST_ASSERT_EQUAL_INT(0, pouch_work_reschedule(&ctx.dwork, POUCH_MSEC(20)));
    vTaskDelay(pdMS_TO_TICKS(60));
    TEST_ASSERT_EQUAL_INT(1, ctx.call_count);
}

void test_delayable_work_stale_expiry_after_cancel(void)
{
    static struct test_dwork_ctx ctx = {.call_count = 0};

    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_MSEC(20)));
    pouch_work_cancel_delayable(&ctx.dwork);
    test_dwork_stale_expiry(&ctx);
    TEST_ASSERT_EQUAL_INT(0, ctx.call_count);

    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_MSEC(20)));
    vTaskDelay(pdMS_TO_TICKS(60));
    TEST_ASSERT_EQUAL_INT(1, ctx.call_count);
}

void test_delayable_work_stale_expiry_after_reschedule_forever(void)
{
    static struct test_dwork_ctx ctx = {.call_count = 0};

    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_MSEC(20)));
    TEST_ASSERT_EQUAL_INT(0, pouch_work_reschedule(&ctx.dwork, POUCH_FOREVER));
    test_dwork_stale_expiry(&ctx);
    TEST_ASSERT_EQUAL_INT(0, ctx.call_count);

    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_MSEC(20)));
    vTaskDelay(pdMS_TO_TICKS(60));
    TEST_ASSERT_EQUAL_INT(0, ctx.call_count);

    pouch_work_cancel_delayable(&ctx.dwork);
}

/* As in Zephyr, work whose delay has ended runs, and runs again after the new delay */
void test_delayable_work_reschedule_after_delay_ended(void)
{
    static struct test_dwork_ctx busy = {.call_count = 0};
    static struct test_dwork_ctx ctx = {.call_count = 0};

    pouch_work_delayable_init(&busy.dwork, test_dwork_slow_handler);
    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&busy.dwork, POUCH_NO_WAIT));
    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_MSEC(20)));

    vTaskDelay(pdMS_TO_TICKS(50));
    TEST_ASSERT_EQUAL_INT(0, ctx.call_count);
    TEST_ASSERT_EQUAL_INT(0, pouch_work_reschedule(&ctx.dwork, POUCH_MSEC(150)));

    vTaskDelay(pdMS_TO_TICKS(100));
    TEST_ASSERT_EQUAL_INT(1, ctx.call_count);
    vTaskDelay(pdMS_TO_TICKS(150));
    TEST_ASSERT_EQUAL_INT(2, ctx.call_count);
}

/* The handler of `busy` keeps the work thread for 100 ms */
void test_delayable_work_schedule_while_queued(void)
{
    static struct test_dwork_ctx busy = {.call_count = 0};
    static struct test_dwork_ctx ctx = {.call_count = 0};

    pouch_work_delayable_init(&busy.dwork, test_dwork_slow_handler);
    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&busy.dwork, POUCH_NO_WAIT));
    vTaskDelay(pdMS_TO_TICKS(10));
    TEST_ASSERT_EQUAL_INT(1, busy.call_count);

    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_NO_WAIT));
    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_MSEC(150)));

    vTaskDelay(pdMS_TO_TICKS(300));
    TEST_ASSERT_EQUAL_INT(1, ctx.call_count);

    pouch_work_cancel_delayable(&ctx.dwork);
}

void test_delayable_work_schedule_after_delay_ended(void)
{
    static struct test_dwork_ctx busy = {.call_count = 0};
    static struct test_dwork_ctx ctx = {.call_count = 0};

    pouch_work_delayable_init(&busy.dwork, test_dwork_slow_handler);
    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&busy.dwork, POUCH_NO_WAIT));
    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_MSEC(20)));

    /* The delay has ended, but the work thread is still busy */
    vTaskDelay(pdMS_TO_TICKS(50));
    TEST_ASSERT_EQUAL_INT(0, ctx.call_count);
    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_MSEC(150)));

    vTaskDelay(pdMS_TO_TICKS(350));
    TEST_ASSERT_EQUAL_INT(1, ctx.call_count);

    pouch_work_cancel_delayable(&ctx.dwork);
}

/* The handler of `busy` keeps the work thread while the work is submitted and cancelled */
void test_delayable_work_cancel_resubmit(void)
{
    static struct test_dwork_ctx busy = {.call_count = 0};
    static struct test_dwork_ctx ctx = {.call_count = 0};
    int failed = 0;

    pouch_work_delayable_init(&busy.dwork, test_dwork_slow_handler);
    pouch_work_delayable_init(&ctx.dwork, test_dwork_handler);

    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&busy.dwork, POUCH_NO_WAIT));
    vTaskDelay(pdMS_TO_TICKS(10));
    TEST_ASSERT_EQUAL_INT(1, busy.call_count);

    for (int i = 0; i < 20; i++)
    {
        failed += (0 != pouch_work_schedule(&ctx.dwork, POUCH_NO_WAIT));
        pouch_work_cancel_delayable(&ctx.dwork);
    }

    TEST_ASSERT_EQUAL_INT(0, failed);
    TEST_ASSERT_EQUAL_INT(0, pouch_work_schedule(&ctx.dwork, POUCH_NO_WAIT));

    vTaskDelay(pdMS_TO_TICKS(200));
    TEST_ASSERT_EQUAL_INT(1, ctx.call_count);
}

TEST_CASE("Delayable Work", "[pouch][dwork]")
{
    RUN_TEST(test_delayable_work_init);
    RUN_TEST(test_delayable_work_schedule_no_wait);
    RUN_TEST(test_delayable_work_schedule_delayed);
    RUN_TEST(test_delayable_work_schedule_long);
    RUN_TEST(test_delayable_work_reschedule);
    RUN_TEST(test_delayable_work_cancel);
    RUN_TEST(test_delayable_work_schedule_multiple);
    RUN_TEST(test_delayable_work_reinit);
    RUN_TEST(test_delayable_work_schedule_keeps_pending);
    RUN_TEST(test_delayable_work_schedule_forever);
    RUN_TEST(test_delayable_work_reschedule_forever);
    RUN_TEST(test_delayable_work_cancel_forever);
    RUN_TEST(test_delayable_work_stale_expiry_after_reschedule);
    RUN_TEST(test_delayable_work_stale_expiry_after_cancel);
    RUN_TEST(test_delayable_work_stale_expiry_after_reschedule_forever);
    RUN_TEST(test_delayable_work_reschedule_after_delay_ended);
    RUN_TEST(test_delayable_work_schedule_while_queued);
    RUN_TEST(test_delayable_work_schedule_after_delay_ended);
    RUN_TEST(test_delayable_work_cancel_resubmit);
}

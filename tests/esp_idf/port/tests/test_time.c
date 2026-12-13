#include "unity.h"
#include "pouch/port.h"
#include <freertos/FreeRTOS.h>

/* A timepoint is one tick later than its timeout, as the current tick may be almost over */
#define TICK_MS DIV_ROUND_UP(1000, configTICK_RATE_HZ)

void test_timepoint(void)
{
    pouch_timepoint_t timepoint;

    timepoint = pouch_timepoint_get(POUCH_FOREVER);
    TEST_ASSERT_EQUAL(pouch_timepoint_timeout(timepoint), POUCH_FOREVER);

    timepoint = pouch_timepoint_get(POUCH_NO_WAIT);
    TEST_ASSERT_EQUAL(pouch_timepoint_timeout(timepoint), POUCH_NO_WAIT);

    timepoint = pouch_timepoint_get(1000);
    TEST_ASSERT_TRUE(pouch_timepoint_timeout(timepoint) > 0);
}

void test_timepoint_timeout_in_msec(void)
{
    pouch_timepoint_t timepoint = pouch_timepoint_get(POUCH_SECONDS(1));
    pouch_timeout_t remaining = pouch_timepoint_timeout(timepoint);

    TEST_ASSERT_INT32_WITHIN(100, POUCH_SECONDS(1) + TICK_MS, remaining);
}

void test_timeout_to_ticks_sentinels(void)
{
    TEST_ASSERT_EQUAL_UINT32(0, pouch_timeout_to_freertos_ticks(POUCH_NO_WAIT));
    TEST_ASSERT_EQUAL_UINT32(portMAX_DELAY, pouch_timeout_to_freertos_ticks(POUCH_FOREVER));
}

/* One tick more than the rounded-up timeout, as the current tick may be almost over */
void test_timeout_to_ticks_rounds_up(void)
{
    TEST_ASSERT_EQUAL_UINT32(2, pouch_timeout_to_freertos_ticks(POUCH_MSEC(1)));
    TEST_ASSERT_EQUAL_UINT32(configTICK_RATE_HZ + 1,
                             pouch_timeout_to_freertos_ticks(POUCH_SECONDS(1)));
    TEST_ASSERT_EQUAL_UINT32(configTICK_RATE_HZ + 2,
                             pouch_timeout_to_freertos_ticks(POUCH_MSEC(1001)));
}

void test_timeout_to_ticks_long(void)
{
    TEST_ASSERT_EQUAL_UINT32(24 * 60 * 60 * configTICK_RATE_HZ + 1,
                             pouch_timeout_to_freertos_ticks(POUCH_SECONDS(24 * 60 * 60)));
}

void test_timepoint_sentinels_at_any_tick(void)
{
    const uint64_t now = 0x123456789ULL;

    pouch_timepoint_t forever = pouch_freertos_timepoint_calc(now, POUCH_FOREVER);
    pouch_timepoint_t no_wait = pouch_freertos_timepoint_calc(now, POUCH_NO_WAIT);

    TEST_ASSERT_EQUAL_INT32(POUCH_FOREVER, pouch_freertos_timepoint_timeout(forever, now + 1000));
    TEST_ASSERT_EQUAL_INT32(POUCH_NO_WAIT, pouch_freertos_timepoint_timeout(no_wait, now));
}

void test_timepoint_after_2_31_ticks(void)
{
    const uint64_t now = 1ULL << 31;

    pouch_timepoint_t tp = pouch_freertos_timepoint_calc(now, POUCH_SECONDS(2));

    TEST_ASSERT_EQUAL_INT32(POUCH_SECONDS(2) + TICK_MS, pouch_freertos_timepoint_timeout(tp, now));
    TEST_ASSERT_EQUAL_INT32(POUCH_SECONDS(1) + TICK_MS,
                            pouch_freertos_timepoint_timeout(tp, now + configTICK_RATE_HZ));
}

void test_timepoint_across_tick_count_wrap(void)
{
    const uint64_t now = (1ULL << 32) - configTICK_RATE_HZ / 2;

    pouch_timepoint_t tp = pouch_freertos_timepoint_calc(now, POUCH_SECONDS(2));

    TEST_ASSERT_EQUAL_INT32(POUCH_SECONDS(2) + TICK_MS, pouch_freertos_timepoint_timeout(tp, now));
    TEST_ASSERT_EQUAL_INT32(POUCH_SECONDS(1) + TICK_MS,
                            pouch_freertos_timepoint_timeout(tp, now + configTICK_RATE_HZ));
    TEST_ASSERT_EQUAL_INT32(TICK_MS,
                            pouch_freertos_timepoint_timeout(tp, now + 2 * configTICK_RATE_HZ));
    TEST_ASSERT_EQUAL_INT32(POUCH_NO_WAIT,
                            pouch_freertos_timepoint_timeout(tp, now + 2 * configTICK_RATE_HZ + 1));
}

/* Each wait for the time left is one of several in a row, as in pouch_uplink_entry_write() */
void test_timepoint_successive_waits(void)
{
    const uint64_t start = 0x123456789ULL;
    const uint64_t timeout_ticks = DIV_ROUND_UP(10 * configTICK_RATE_HZ, 1000);

    pouch_timepoint_t tp = pouch_freertos_timepoint_calc(start, POUCH_MSEC(10));

    /* The first tick may have been almost over at the start, so timeout_ticks ticks later,
     * less than the timeout has passed */
    for (uint64_t now = start; now <= start + timeout_ticks; now++)
    {
        int32_t left = pouch_freertos_timepoint_timeout(tp, now);

        TEST_ASSERT_GREATER_THAN_INT32(0, left);
        uint64_t end = now + pouch_timeout_to_freertos_ticks(left);

        TEST_ASSERT_TRUE(end >= tp);
        TEST_ASSERT_TRUE(end <= tp + 2);
    }

    TEST_ASSERT_EQUAL_INT32(POUCH_NO_WAIT,
                            pouch_freertos_timepoint_timeout(tp, start + timeout_ticks + 1));
}

TEST_CASE("Time", "[pouch][time]")
{
    RUN_TEST(test_timepoint);
    RUN_TEST(test_timepoint_timeout_in_msec);
    RUN_TEST(test_timeout_to_ticks_sentinels);
    RUN_TEST(test_timeout_to_ticks_rounds_up);
    RUN_TEST(test_timeout_to_ticks_long);
    RUN_TEST(test_timepoint_sentinels_at_any_tick);
    RUN_TEST(test_timepoint_after_2_31_ticks);
    RUN_TEST(test_timepoint_across_tick_count_wrap);
    RUN_TEST(test_timepoint_successive_waits);
}

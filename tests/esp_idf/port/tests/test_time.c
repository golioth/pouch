#include "unity.h"
#include "pouch/port.h"
#include <freertos/FreeRTOS.h>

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

    TEST_ASSERT_INT32_WITHIN(100, POUCH_MSEC(950), remaining);
}

void test_timeout_to_ticks_sentinels(void)
{
    TEST_ASSERT_EQUAL_UINT32(0, pouch_timeout_to_freertos_ticks(POUCH_NO_WAIT));
    TEST_ASSERT_EQUAL_UINT32(portMAX_DELAY, pouch_timeout_to_freertos_ticks(POUCH_FOREVER));
}

void test_timeout_to_ticks_rounds_up(void)
{
    TEST_ASSERT_EQUAL_UINT32(1, pouch_timeout_to_freertos_ticks(POUCH_MSEC(1)));
    TEST_ASSERT_EQUAL_UINT32(configTICK_RATE_HZ, pouch_timeout_to_freertos_ticks(POUCH_SECONDS(1)));
    TEST_ASSERT_EQUAL_UINT32(configTICK_RATE_HZ + 1,
                             pouch_timeout_to_freertos_ticks(POUCH_MSEC(1001)));
}

void test_timeout_to_ticks_long(void)
{
    TEST_ASSERT_EQUAL_UINT32(24 * 60 * 60 * configTICK_RATE_HZ,
                             pouch_timeout_to_freertos_ticks(POUCH_SECONDS(24 * 60 * 60)));
}

TEST_CASE("Time", "[pouch][time]")
{
    RUN_TEST(test_timepoint);
    RUN_TEST(test_timepoint_timeout_in_msec);
    RUN_TEST(test_timeout_to_ticks_sentinels);
    RUN_TEST(test_timeout_to_ticks_rounds_up);
    RUN_TEST(test_timeout_to_ticks_long);
}

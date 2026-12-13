#include <stdio.h>
#include <stdbool.h>
#include <time.h>
#include <unity.h>
#include <pouch/port.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define SEM_INIT_COUNT 1
#define SEM_LIMIT 2

POUCH_SEM_DEFINE(static_sem, 0, 1);

void test_sem_init_give_take(void)
{
    pouch_sem_t sem;
    int ret;

    // Initialize semaphore
    ret = pouch_sem_init(&sem, SEM_INIT_COUNT, SEM_LIMIT);
    TEST_ASSERT_EQUAL_INT(0, ret);

    // Take should succeed (count goes from 1 to 0)
    ret = pouch_sem_take(&sem, POUCH_NO_WAIT);
    TEST_ASSERT_EQUAL_INT(0, ret);

    // Take again should fail (count is 0)
    ret = pouch_sem_take(&sem, POUCH_NO_WAIT);
    TEST_ASSERT_NOT_EQUAL(0, ret);

    // Give should increment count
    pouch_sem_give(&sem);

    // Take should succeed again
    ret = pouch_sem_take(&sem, POUCH_NO_WAIT);
    TEST_ASSERT_EQUAL_INT(0, ret);
}

void test_sem_reset(void)
{
    pouch_sem_t sem;
    int ret;

    ret = pouch_sem_init(&sem, 0, SEM_LIMIT);
    TEST_ASSERT_EQUAL_INT(0, ret);

    // Give to increment count
    pouch_sem_give(&sem);

    // Reset should set count to 0
    pouch_sem_reset(&sem);

    // Take should fail (count is 0)
    ret = pouch_sem_take(&sem, POUCH_NO_WAIT);
    TEST_ASSERT_NOT_EQUAL(0, ret);
}

void test_sem_static_define(void)
{
#ifdef linux
    /* Linux doesn't run ESP_SYSTEM_INIT_FN so we do it manually */
    static_semaphore_init_static_sem();
#endif

    int ret;
    TEST_ASSERT_NOT_NULL(&static_sem);

    // Give to increment count from 0 to 1
    pouch_sem_give(&static_sem);

    // Take should succeed (count goes from 1 to 0)
    ret = pouch_sem_take(&static_sem, POUCH_NO_WAIT);
    TEST_ASSERT_EQUAL_INT(0, ret);

    // Take again should fail (count is 0)
    ret = pouch_sem_take(&static_sem, POUCH_NO_WAIT);
    TEST_ASSERT_NOT_EQUAL(0, ret);
}

void test_sem_take_timeout_in_msec(void)
{
    pouch_sem_t sem;
    int ret;

    ret = pouch_sem_init(&sem, 0, SEM_LIMIT);
    TEST_ASSERT_EQUAL_INT(0, ret);

    TickType_t start = xTaskGetTickCount();
    ret = pouch_sem_take(&sem, POUCH_MSEC(200));
    TickType_t elapsed_ms = pdTICKS_TO_MS(xTaskGetTickCount() - start);

    TEST_ASSERT_NOT_EQUAL(0, ret);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(200, elapsed_ms);
    TEST_ASSERT_LESS_THAN_UINT32(300, elapsed_ms);
}

static int64_t monotonic_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t) ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

void test_sem_take_waits_full_timeout_from_mid_tick(void)
{
    const int64_t tick_us = 1000000 / configTICK_RATE_HZ;
    pouch_sem_t sem;

    TEST_ASSERT_EQUAL_INT(0, pouch_sem_init(&sem, 0, SEM_LIMIT));

    /* Start half way through a tick */
    vTaskDelay(1);
    int64_t tick_start = monotonic_us();
    while (monotonic_us() - tick_start < tick_us / 2)
    {
    }

    int64_t start = monotonic_us();
    int ret = pouch_sem_take(&sem, POUCH_MSEC(1000 / configTICK_RATE_HZ));
    int64_t elapsed = monotonic_us() - start;

    TEST_ASSERT_NOT_EQUAL(0, ret);
    TEST_ASSERT_GREATER_OR_EQUAL_INT32((int32_t) tick_us, (int32_t) elapsed);
}

TEST_CASE("Semaphores", "[pouch][semaphore]")
{
    RUN_TEST(test_sem_init_give_take);
    RUN_TEST(test_sem_reset);
    RUN_TEST(test_sem_static_define);
    RUN_TEST(test_sem_take_timeout_in_msec);
    RUN_TEST(test_sem_take_waits_full_timeout_from_mid_tick);
}

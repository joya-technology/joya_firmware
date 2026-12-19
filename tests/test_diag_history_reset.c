#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include "diag_history.h"

static uint32_t random_value = 7;
uint32_t sys_rand32_get(void) { return random_value; }
uint32_t k_uptime_get_32(void) { return 12345; }

static void expect_empty(uint32_t previous_boot)
{
    diag_range_t range;
    diag_record_t record;
    diag_get_range(&range);
    assert(range.first == 1 && range.next == 1 && range.overwritten == 0);
    assert(diag_boot_id() != previous_boot && diag_boot_id() != 0);
    assert(diag_read(1, &record) == -ENOENT);
}

int main(void)
{
    diag_history_init(0, 1);
    uint32_t old = diag_boot_id();
    diag_history_reset();
    expect_empty(old);
    old = diag_boot_id();
    diag_history_reset(); /* Already empty. */
    expect_empty(old);

    diag_set_snapshot(4, DIAG_CTX_AUTH | DIAG_CTX_ROUTINE);
    diag_set_battery_mv(3700);
    diag_record(DIAG_EV_BUTTON, 2, 3);
    diag_record(DIAG_EV_ADC, 0, 5);
    old = diag_boot_id();
    random_value = old; /* Force the collision fallback. */
    diag_history_reset();
    expect_empty(old);
    diag_record(DIAG_EV_BUTTON, 8, 9);
    diag_record_t record;
    assert(diag_read(1, &record) == 0);
    assert(record.seq == 1 && record.event_id == DIAG_EV_BUTTON);
    assert(record.fsm_state == 4 && record.battery_mv == 3700);
    assert(record.context == (DIAG_CTX_AUTH | DIAG_CTX_ROUTINE));

    for (unsigned i = 0; i < CONFIG_JOYA_DIAG_CAPACITY + 2; ++i)
        diag_record(DIAG_EV_ADC, 0, i);
    diag_range_t range;
    diag_get_range(&range);
    assert(range.overwritten == 3 && range.first == 4);
    old = diag_boot_id();
    diag_retry_attempt(DIAG_RETRY_ADC, 1, -EIO);
    diag_history_reset();
    expect_empty(old);
    diag_retry_end(DIAG_RETRY_ADC, DIAG_END_STATE);
    diag_get_range(&range);
    assert(range.next == 1); /* No summary or end from the old history. */
    diag_retry_attempt(DIAG_RETRY_ADC, 1, -EIO);
    assert(diag_read(1, &record) == 0 && record.event_id == DIAG_EV_RETRY_FIRST);
    diag_record_t batch[2];
    uint32_t next;
    assert(diag_read_many(1, batch, 2, &next) == 1 && next == 2);
    diag_record_at(DIAG_EV_BUTTON_PRESS, 0, 0, 1000);
    diag_record_at(DIAG_EV_BUTTON_RELEASE, 0, 275, 1275);
    assert(diag_read(2, &record) == 0 &&
           record.event_id == DIAG_EV_BUTTON_PRESS && record.uptime_ms == 1000);
    assert(diag_read(3, &record) == 0 &&
           record.event_id == DIAG_EV_BUTTON_RELEASE &&
           record.uptime_ms == 1275 && record.arg32 == 275);
    return 0;
}

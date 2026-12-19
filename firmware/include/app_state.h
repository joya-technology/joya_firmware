#ifndef APP_STATE_H
#define APP_STATE_H

#define SIZE_APP_ID 16

#include "ble_driver.h"
#include "app_comm.h"
#include "flash_memory.h"
#include "haptics.h"

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/kernel.h>

#define BLE_SETUP_TIMEOUT_MS 90000

typedef enum {
    STATE_UNPAIRED,
    STATE_SETUP_MODE,
    STATE_SETUP_WAITING_IDENTIFIER,
    STATE_SETUP_WAITING_NEW_IDENTIFIER,
    STATE_WAITING_NOTIFICATION_ENABLE,
    STATE_BONDED_DISCONNECTED,
    STATE_AUTHENTICATED,
    STATE_EMERGENCY
} app_state_t;

typedef enum {
    // BUTTON EVENTS
    EV_BTN_1_PULSE,
    EV_BTN_2_PULSE,
    EV_BTN_FACTORY_THRESHOLD,
    EV_BTN_SUSPEND_REQUEST,
    EV_BTN_EMERGENCY,   
    EV_BTN_FACTORY_RESET,
    EV_BOOT_TEST_SETUP_REQUEST,

    // JOYA EVENTS
    EV_APP_IDENTIFIER_RECEIVED,
    EV_EMERGENCY_RETRY,
    EV_BATTERY_LEVEL_1,
    EV_BATTERY_LEVEL_2,
    EV_BATTERY_NORMAL,
    EV_BATTERY_RECHECK_DONE,
    EV_CRITICAL_WINDOW_TIMEOUT,
    
    // CONNECTION EVENTS
    EV_BLE_CONNECTED,
    EV_BLE_DISCONNECTED,
    EV_BLE_TIMEOUT,
    EV_BLE_RESTART_ADVERTISING,
    EV_BLE_ADV_INTERVAL_UPDATE,
    EV_BLE_NOTIFY_ENABLED,
    EV_BLE_BATTERY_NOTIFY_ENABLED,
    EV_AUTH_DELIVERY_RETRY,

    // APPLICATION EVENTS
    EV_APP_STOP_EMERGENCY,     
    EV_APP_FOLLOW_ME,
    EV_APP_FRIEND_ROUTINE,
    EV_APP_ROUTINE_ACK,
    EV_APP_BATTERY_DIAGNOSTIC,
    EV_APP_ACK_EMERGENCY,
    EV_APP_FRIEND_EMERGENCY,
    EV_APP_OTA_ENABLE,
    EV_APP_OTA_DISABLE,
    EV_APP_HAPTIC_DIAGNOSTIC,
    EV_APP_DIAG_HISTORY_ENABLE,
    EV_APP_DIAG_HISTORY_DISABLE,
    EV_OTA_UPDATE_STOPPED,
    EV_HAPTICS_SUSPEND_DONE,
    EV_HAPTICS_FACTORY_DONE
} event_type_t;

typedef struct {
    event_type_t type;
    struct bt_conn *conn;
    uint8_t app_id[SIZE_APP_ID];
} app_event_t;

/**
 * @brief Process an application event.
 * @param event The event to process.
 */
void process_event(const app_event_t *entry);

/**
 * @brief Run the finite state machine thread loop.
 * This function initializes the work structures and enters the main event loop.
 */
void fsm_thread_loop(void);

/**
 * @brief Add an event to the event queue.
 * @param event The event to add.
 * @return 0 on success, or a negative error code on failure.
 */
int add_event(event_type_t event);
int add_event_for_conn(event_type_t event, struct bt_conn *conn, const uint8_t *app_id);

/** Number of events waiting for the FSM thread. */
unsigned int app_state_pending_events(void);

/**
 * @brief Get the current application state.
 * @return The current application state.
 */
app_state_t get_current_state(void);

/** Start Setup Mode from the FSM for an MCUboot Test image and report advertising status. */
int app_start_test_setup(void);

#endif // APP_STATE_H

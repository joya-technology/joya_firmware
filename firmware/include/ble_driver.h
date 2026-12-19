#ifndef BLE_DRIVER_H
#define BLE_DRIVER_H

#include <stdint.h>
#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/bluetooth/gatt.h>
#include "ibeacon_policy.h"
#include "app_state.h"
#include "app_comm.h"

// --- UUIDs of JOYA custom service ---
// Main service UUID

// JOYA COMMANDS SERVICE
#define BT_UUID_JOYA_COMMANDS_SERVICE_VAL       BT_UUID_128_ENCODE(0xa407e00a, 0x00c1, 0x464d, 0x9173, 0x2cb8be585000)
#define BT_UUID_JOYA_TX_VAL                     BT_UUID_128_ENCODE(0xa407e00a, 0x00c1, 0x464d, 0x9173, 0x2cb8be585001)
#define BT_UUID_JOYA_RX_VAL                     BT_UUID_128_ENCODE(0xa407e00a, 0x00c1, 0x464d, 0x9173, 0x2cb8be585002)

// JOYA AUTHENTICATION SERVICE
#define BT_UUID_JOYA_AUTH_SERVICE_VAL           BT_UUID_128_ENCODE(0xa407e00a, 0x00c1, 0x464d, 0x9173, 0x2cb8be585100)
#define BT_UUID_JOYA_RX_AUTH_VAL                BT_UUID_128_ENCODE(0xa407e00a, 0x00c1, 0x464d, 0x9173, 0x2cb8be585101)

// JOYA CONFIGURATION SERVICE
#define BT_UUID_JOYA_CONFIG_SERVICE_VAL         BT_UUID_128_ENCODE(0xa407e00a, 0x00c1, 0x464d, 0x9173, 0x2cb8be585200)
#define BT_UUID_JOYA_NAME_VAL                   BT_UUID_128_ENCODE(0xa407e00a, 0x00c1, 0x464d, 0x9173, 0x2cb8be585201)
#define BT_UUID_JOYA_DIAGNOSTICS_VAL            BT_UUID_128_ENCODE(0xa407e00a, 0x00c1, 0x464d, 0x9173, 0x2cb8be585202)

// JOYA BATTERY SERVICE: change = 0/1/2; measurement = battery voltage in mV
#define BT_UUID_JOYA_BATTERY_SERVICE_VAL        BT_UUID_128_ENCODE(0xa407e00a, 0x00c1, 0x464d, 0x9173, 0x2cb8be585300)
#define BT_UUID_JOYA_BATTERY_CHANGE_VAL         BT_UUID_128_ENCODE(0xa407e00a, 0x00c1, 0x464d, 0x9173, 0x2cb8be585301)
#define BT_UUID_JOYA_BATTERY_MEASUREMENT_VAL    BT_UUID_128_ENCODE(0xa407e00a, 0x00c1, 0x464d, 0x9173, 0x2cb8be585302)

#define BT_UUID_JOYA_HISTORY_SERVICE_VAL        BT_UUID_128_ENCODE(0xa407e00a, 0x00c1, 0x464d, 0x9173, 0x2cb8be585400)
#define BT_UUID_JOYA_HISTORY_INFO_VAL           BT_UUID_128_ENCODE(0xa407e00a, 0x00c1, 0x464d, 0x9173, 0x2cb8be585401)
#define BT_UUID_JOYA_HISTORY_CTRL_VAL           BT_UUID_128_ENCODE(0xa407e00a, 0x00c1, 0x464d, 0x9173, 0x2cb8be585402)
#define BT_UUID_JOYA_HISTORY_DATA_VAL           BT_UUID_128_ENCODE(0xa407e00a, 0x00c1, 0x464d, 0x9173, 0x2cb8be585403)

// JOYA IBEACON: manufacturer data uses UUID bytes in displayed (network) order.
// BT_UUID_128_ENCODE() uses the reversed byte order required by Zephyr BLE UUIDs.
#define JOYA_IBEACON_CONNECTION_UUID_BYTES \
    0xa4, 0x07, 0xe0, 0x0a, 0x00, 0xc1, 0x46, 0x4d, \
    0x91, 0x73, 0x2c, 0xb8, 0xbe, 0x58, 0x60, 0x01

/**
 * @brief Initialize the Bluetooth stack.
 * @return 0 on success, or a negative error code on failure.
 */
int ble_driver_init(void);
bool ble_is_current_conn(struct bt_conn *conn);
bool ble_has_connection(void);
bool ble_is_authenticated_conn(struct bt_conn *conn);
bool ble_mark_authenticated_conn(struct bt_conn *conn);
bool ble_commands_subscribed_for_conn(struct bt_conn *conn);
/* Diagnostics transport: zero means no authenticated subscribed session. */
uint32_t ble_diagnostics_session(void);
int ble_diagnostics_notify_for_session(uint32_t session,
                                       const uint8_t *data, uint16_t len);

/* Used for the authentication ACK/NACK on the connection that supplied APP_ID. */
int ble_send_event_for_conn(struct bt_conn *conn, uint8_t event_byte);
/* Only sends on the currently authenticated, subscribed connection. */
int ble_send_event_authenticated(uint8_t event_byte);
int ble_send_payload_authenticated(const uint8_t *data, uint16_t len);

/** Notify the confirmed battery level on the change characteristic. */
int ble_send_battery_change(uint8_t level);

/** Notify battery voltage in mV as an unsigned 16-bit little-endian value. */
int ble_send_battery_measurement(int32_t voltage_mv);

/**
 * @brief Start advertising for a new connection or reconnection.
 * @param is_new_connection Set to true for new connections (JOYA SETUP), false for reconnections (JOYA).
 * @param reset_progression Restart reconnect intervals from fast advertising.
 * @return 0 on success, or a negative error code on failure.
 */
int ble_start_setup_advertising(bool is_new_connection, bool reset_progression);
int ble_update_reconnect_advertising(void);

/* Runs the connection iBeacon only while connectable advertising is active. */
int ble_set_ibeacon_mode(ble_ibeacon_mode_t mode);


/**
 * @brief Stop any ongoing advertising.
 * @return 0 on success, or a negative error code on failure.
 */
int ble_stop_advertising(void);

/**
 * @brief Force a Bluetooth disconnection and stop advertising.
 * @return 0 on success, or a negative error code on failure.
 */
int ble_disconnect(void);

int ble_start_setup_advertising_backup(void);

#endif // BLE_DRIVER_H

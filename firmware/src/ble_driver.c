#include "ble_driver.h"
#include "flash_memory.h"
#include "ota_access.h"
#include "diagnostics.h"
#include "diag_history.h"
#include "diag_ble.h"
#include <errno.h>
#include <string.h>

#define JOYA_ADV_NAME_SETUP     "Joya Setup"

#define JOYA_SUFFIX_MAX_LEN     (JOYA_NAME_MAX_LEN - (sizeof(JOYA_NAME_PREFIX) - 1))


/** @brief UUIDs for the GATT services and characteristics */
static struct bt_uuid_128 joya_commands_svc_uuid = BT_UUID_INIT_128(BT_UUID_JOYA_COMMANDS_SERVICE_VAL);

static struct bt_uuid_128 joya_tx_uuid = BT_UUID_INIT_128(BT_UUID_JOYA_TX_VAL);

static struct bt_uuid_128 joya_rx_uuid = BT_UUID_INIT_128(BT_UUID_JOYA_RX_VAL);

static struct bt_uuid_128 joya_auth_svc_uuid = BT_UUID_INIT_128(BT_UUID_JOYA_AUTH_SERVICE_VAL);

static struct bt_uuid_128 joya_rx_auth_uuid = BT_UUID_INIT_128(BT_UUID_JOYA_RX_AUTH_VAL);

static struct bt_uuid_128 joya_config_svc_uuid = BT_UUID_INIT_128(BT_UUID_JOYA_CONFIG_SERVICE_VAL);

static struct bt_uuid_128 joya_name_uuid = BT_UUID_INIT_128(BT_UUID_JOYA_NAME_VAL);
static struct bt_uuid_128 joya_diagnostics_uuid = BT_UUID_INIT_128(BT_UUID_JOYA_DIAGNOSTICS_VAL);

static struct bt_uuid_128 joya_battery_svc_uuid = BT_UUID_INIT_128(BT_UUID_JOYA_BATTERY_SERVICE_VAL);
static struct bt_uuid_128 joya_battery_change_uuid = BT_UUID_INIT_128(BT_UUID_JOYA_BATTERY_CHANGE_VAL);
static struct bt_uuid_128 joya_battery_measurement_uuid = BT_UUID_INIT_128(BT_UUID_JOYA_BATTERY_MEASUREMENT_VAL);


static const struct bt_le_adv_param joya_adv_param = {
	.options = BT_LE_ADV_OPT_CONNECTABLE |
		   BT_LE_ADV_OPT_ONE_TIME |
		   BT_LE_ADV_OPT_USE_NAME,
	.interval_min = BT_GAP_ADV_FAST_INT_MIN_2,
	.interval_max = BT_GAP_ADV_FAST_INT_MAX_2,
	.peer = NULL,
};

/* Advertising intervals are in 0.625 ms units. */
static const uint16_t reconnect_adv_intervals[] = {338, 510, 1216, 2056};
static const uint32_t reconnect_adv_thresholds_ms[] = {
    //30 * 1000, 5 * 60 * 1000, 10 * 60 * 1000, 60 * 60 * 1000
    15 * 1000, 30 * 1000, 45 * 1000, 60 * 1000
};
static atomic_t disconnected_at_ms;
static atomic_t disconnected_at_valid;
static uint8_t reconnect_adv_stage;
static struct k_work_delayable reconnect_adv_work;
/* Mirrors successful legacy start/stop operations and the one-time connection stop. */
static atomic_t connectable_adv_running;
static atomic_t reconnect_adv_enabled;
static atomic_t reconnect_adv_recovering;
static uint32_t reconnect_adv_retry_ms = 5000;

static void reconnect_adv_work_handler(struct k_work *work)
{
    ARG_UNUSED(work);
    if (atomic_get(&reconnect_adv_enabled) &&
        (atomic_get(&connectable_adv_running) ||
         atomic_get(&reconnect_adv_recovering)) &&
        add_event(EV_BLE_ADV_INTERVAL_UPDATE) != 0 &&
        atomic_get(&reconnect_adv_enabled)) {
        (void)k_work_reschedule(&reconnect_adv_work, K_SECONDS(5));
    }
}

static uint8_t reconnect_stage_for_elapsed(uint32_t elapsed_ms)
{
    uint8_t stage = 0;
    while (stage < ARRAY_SIZE(reconnect_adv_thresholds_ms) &&
           elapsed_ms >= reconnect_adv_thresholds_ms[stage]) {
        stage++;
    }
    return stage;
}

static void schedule_reconnect_adv_stage(void)
{
    if (!atomic_get(&disconnected_at_valid) ||
        emergency_phase_needs_notification(storage_get_emergency_phase()) ||
        !atomic_get(&reconnect_adv_enabled) ||
        !atomic_get(&connectable_adv_running) ||
        reconnect_adv_stage >= ARRAY_SIZE(reconnect_adv_thresholds_ms)) {
        return;
    }
    uint32_t elapsed_ms = k_uptime_get_32() -
        (uint32_t)atomic_get(&disconnected_at_ms);
    uint32_t threshold_ms = reconnect_adv_thresholds_ms[reconnect_adv_stage];
    (void)k_work_reschedule(&reconnect_adv_work,
                            K_MSEC(elapsed_ms >= threshold_ms ? 0 :
                                   threshold_ms - elapsed_ms));
}

static struct bt_le_adv_param reconnect_adv_param(uint8_t stage)
{
    struct bt_le_adv_param param = joya_adv_param;
    if (stage > 0) {
        param.interval_min = reconnect_adv_intervals[stage - 1];
        param.interval_max = param.interval_min;
    }
    return param;
}

/* The connection iBeacon uses a legacy advertising set. The final byte is a
 * placeholder measured-power value until it is calibrated on hardware.
 */
static const struct bt_le_adv_param ibeacon_adv_param = {
    .options = 0, /* Legacy, non-connectable, non-scannable. */
    .interval_min = BT_GAP_ADV_SLOW_INT_MIN,
    .interval_max = BT_GAP_ADV_SLOW_INT_MAX,
    .peer = NULL,
};

static const struct bt_data connection_ibeacon_ad[] = {
    BT_DATA_BYTES(BT_DATA_FLAGS, BT_LE_AD_NO_BREDR),
    BT_DATA_BYTES(BT_DATA_MANUFACTURER_DATA,
                  0x4c, 0x00, 0x02, 0x15,
                  JOYA_IBEACON_CONNECTION_UUID_BYTES,
                  0x00, 0x01, 0x00, 0x01, 0xc8),
};

static struct bt_le_ext_adv *ibeacon_adv;
static bool ibeacon_running;
static K_MUTEX_DEFINE(ibeacon_mutex);

static int ibeacon_stop(void)
{
    int err = 0;

    k_mutex_lock(&ibeacon_mutex, K_FOREVER);
    bool was_running = ibeacon_running;
    if (ibeacon_running) {
        err = bt_le_ext_adv_stop(ibeacon_adv);
        if (err == 0 || err == -EALREADY) {
            ibeacon_running = false;
            err = 0;
        }
    }
    k_mutex_unlock(&ibeacon_mutex);
    if (err < 0) {
        diagnostics_report_error(DIAG_ERROR_BLE);
    }
    if (was_running || err) diag_record(DIAG_EV_IBEACON, 0, (uint32_t)err);
    return err;
}

int ble_set_ibeacon_mode(ble_ibeacon_mode_t mode)
{
    int err = 0;
    bool is_running;
    if (mode > BLE_IBEACON_CONNECTION) {
        return -EINVAL;
    }

    k_mutex_lock(&ibeacon_mutex, K_FOREVER);
    bool was_running = ibeacon_running;
    if (mode == BLE_IBEACON_OFF || !atomic_get(&connectable_adv_running) ||
        ble_has_connection()) {
        if (ibeacon_running) {
            err = bt_le_ext_adv_stop(ibeacon_adv);
            if (err == 0 || err == -EALREADY) {
                ibeacon_running = false;
                err = 0;
            }
        }
        goto out;
    }

    if (ibeacon_running) {
        goto out;
    }
    if (atomic_get(&connectable_adv_running) && !ble_has_connection()) {
        err = bt_le_ext_adv_start(ibeacon_adv, BT_LE_EXT_ADV_START_DEFAULT);
        if (err == 0) {
            ibeacon_running = true;
        }
    }
out:
    is_running = ibeacon_running;
    k_mutex_unlock(&ibeacon_mutex);
    if (was_running != is_running || err)
        diag_record(DIAG_EV_IBEACON, is_running ? (uint16_t)mode + 1u : 0,
                    (uint32_t)err);
    if (err < 0) {
        diagnostics_report_error(DIAG_ERROR_BLE);
    }
    return err;
}

static void ibeacon_stop_on_connection(struct k_work *work)
{
    ARG_UNUSED(work);

    k_mutex_lock(&ibeacon_mutex, K_FOREVER);
    if (ibeacon_running &&
        (ble_has_connection() || !atomic_get(&connectable_adv_running))) {
        int err = bt_le_ext_adv_stop(ibeacon_adv);
        if (err == 0 || err == -EALREADY) {
            ibeacon_running = false;
        } else {
            diagnostics_report_error(DIAG_ERROR_BLE);
            diag_record(DIAG_EV_IBEACON, 0, (uint32_t)err);
        }
    }
    k_mutex_unlock(&ibeacon_mutex);
}

K_WORK_DEFINE(ibeacon_stop_work, ibeacon_stop_on_connection);

/** @brief Current connection */
static struct bt_conn *current_conn = NULL;
static bool current_conn_authenticated = false;
static bool notify_enabled = false;
static bool battery_change_notify_enabled = false;
static bool battery_measurement_notify_enabled = false;
static bool diagnostics_notify_enabled;
static uint32_t diagnostics_session_epoch = 1;

static K_MUTEX_DEFINE(conn_mutex);

/**
 * CALLBACKS (see app_comm.c)
 */

static void on_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value) {
    ARG_UNUSED(attr);
    bool enabled = (value == BT_GATT_CCC_NOTIFY);
    struct bt_conn *conn = NULL;

    k_mutex_lock(&conn_mutex, K_FOREVER);
    notify_enabled = enabled;
    if (enabled && current_conn) {
        conn = bt_conn_ref(current_conn);
    }
    k_mutex_unlock(&conn_mutex);

    if (conn) {
        (void)add_event_for_conn(EV_BLE_NOTIFY_ENABLED, conn, NULL);
        bt_conn_unref(conn);
    }
}

static void on_battery_change_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
    ARG_UNUSED(attr);
    bool enabled = (value == BT_GATT_CCC_NOTIFY);
    k_mutex_lock(&conn_mutex, K_FOREVER);
    battery_change_notify_enabled = enabled;
    k_mutex_unlock(&conn_mutex);
    if (enabled) {
        (void)add_event(EV_BLE_BATTERY_NOTIFY_ENABLED);
    }
}

static void on_battery_measurement_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
    ARG_UNUSED(attr);
    k_mutex_lock(&conn_mutex, K_FOREVER);
    battery_measurement_notify_enabled = (value == BT_GATT_CCC_NOTIFY);
    k_mutex_unlock(&conn_mutex);
}

static void on_diagnostics_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
    ARG_UNUSED(attr);
    k_mutex_lock(&conn_mutex, K_FOREVER);
    diagnostics_notify_enabled = value == BT_GATT_CCC_NOTIFY;
    k_mutex_unlock(&conn_mutex);
    if (value == BT_GATT_CCC_NOTIFY) {
        diagnostics_request_init_notification();
    }
}

static ssize_t on_rx_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                           const void *buf, uint16_t len, uint16_t offset, uint8_t flags) {
                            
    return on_rx_write_handler(conn, attr, buf, len, offset, flags);
}

static ssize_t on_rx_auth_write(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                                const void *buf, uint16_t len, uint16_t offset, uint8_t flags) {
    return on_rx_auth_write_handler(conn, attr, buf, len, offset, flags);
}


static void on_connected(struct bt_conn *conn, uint8_t err) {
    diag_record(DIAG_EV_BLE_CONNECTED, err, 0);
    if (err == 0) {
        struct bt_conn_info info;
        if (bt_conn_get_info(conn, &info) == 0) {
            diag_record(DIAG_EV_BLE_PARAMS, info.le.interval,
                        ((uint32_t)info.le.latency << 16) | info.le.timeout);
        }
    }
    if (err) {
        // (improvement): decide what to do if connection fails (e.g., retry, log error, etc.)
        return;
    }

    k_mutex_lock(&conn_mutex, K_FOREVER);
    if(current_conn){
        k_mutex_unlock(&conn_mutex);
        int disconnect_err = bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
        diag_record(DIAG_EV_BLE_DISCONNECT_REQUEST, 2, (uint32_t)disconnect_err);
        return;
    }

    current_conn = bt_conn_ref(conn);
    diagnostics_session_epoch++;
    atomic_clear(&connectable_adv_running);
    atomic_clear(&reconnect_adv_enabled);
    atomic_clear(&reconnect_adv_recovering);
    atomic_clear(&disconnected_at_valid);
    (void)k_work_cancel_delayable(&reconnect_adv_work);
    current_conn_authenticated = false;
    notify_enabled = false;
    battery_change_notify_enabled = false;
    battery_measurement_notify_enabled = false;
    diagnostics_notify_enabled = false;

    k_mutex_unlock(&conn_mutex);

    (void)k_work_submit(&ibeacon_stop_work);

    on_connected_handler(conn, err);
}


static void on_disconnected(struct bt_conn *conn, uint8_t reason) {
    diag_record(DIAG_EV_BLE_DISCONNECTED, reason, 0);
    struct bt_conn *old_conn = NULL;
    k_mutex_lock(&conn_mutex, K_FOREVER);

    if(current_conn == conn) {
        old_conn = current_conn;
        current_conn = NULL;
        current_conn_authenticated = false;
        diagnostics_session_epoch++;
        atomic_set(&disconnected_at_ms, (atomic_val_t)k_uptime_get_32());
        atomic_set(&disconnected_at_valid, 1);
        atomic_clear(&reconnect_adv_enabled);
        atomic_clear(&reconnect_adv_recovering);
        reconnect_adv_stage = 0;
        (void)k_work_cancel_delayable(&reconnect_adv_work);
    }

    notify_enabled = false;
    battery_change_notify_enabled = false;
    battery_measurement_notify_enabled = false;
    diagnostics_notify_enabled = false;
    k_mutex_unlock(&conn_mutex);

    if(old_conn) {
        diag_ble_on_disconnect(conn);
        diag_retry_end(DIAG_RETRY_EMERGENCY, DIAG_END_DISCONNECT);
        diag_retry_end(DIAG_RETRY_ROUTINE, DIAG_END_DISCONNECT);
        diag_retry_end(DIAG_RETRY_AUTH, DIAG_END_DISCONNECT);
        ota_access_on_disconnect();
        bt_conn_unref(old_conn);
    }


    on_disconnected_handler(conn, reason);
}

static ssize_t on_name_write(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf, uint16_t len, uint16_t offset, uint8_t flags) {
    ARG_UNUSED(conn);
    ARG_UNUSED(attr);
    ARG_UNUSED(flags);

    // Check authentication
    if (get_current_state() != STATE_AUTHENTICATED) {
        return BT_GATT_ERR(BT_ATT_ERR_AUTHORIZATION);
    }

    // Validate offset
    if (offset != 0) {
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
    }

    // Validate received name
    if (len == 0 || len > JOYA_SUFFIX_MAX_LEN) {
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
    }

    if (memchr(buf, '\0', len) != NULL) {
        return BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
    }

    // Build full name
    char name[JOYA_NAME_MAX_LEN + 1];

    memcpy(name, JOYA_NAME_PREFIX, sizeof(JOYA_NAME_PREFIX) - 1);
    memcpy(name + sizeof(JOYA_NAME_PREFIX) - 1, buf, len);

    name[sizeof(JOYA_NAME_PREFIX) - 1 + len] = '\0';

    // Update Bluetooth device name
    int err = bt_set_name(name);
    if (err) {
        return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
    }

    // Update RAM and persist to Flash
    err = storage_save_name(name);

    if (err < 0) {
        return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
    }

    // Flash failure is non-critical (RAM was updated)
    return len;
}

static ssize_t on_name_read(struct bt_conn *conn,
                            const struct bt_gatt_attr *attr,
                            void *buf, uint16_t len, uint16_t offset)
{
    ARG_UNUSED(attr);

    const char *name = storage_get_name();
    const size_t prefix_len = sizeof(JOYA_NAME_PREFIX) - 1;

    // No custom name configured
    if (strcmp(name, JOYA_ADV_NAME_DEFAULT) == 0) {
        return bt_gatt_attr_read(conn, attr, buf, len, offset, "", 0);
    }

    // Return only the suffix
    if (strncmp(name, JOYA_NAME_PREFIX, prefix_len) != 0) {
        return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
    }

    const char *suffix = name + prefix_len;

    return bt_gatt_attr_read(conn, attr, buf, len, offset,
                             suffix, strlen(suffix));
}

static ssize_t on_diagnostics_read(struct bt_conn *conn,
                                   const struct bt_gatt_attr *attr,
                                   void *buf, uint16_t len, uint16_t offset)
{
    uint8_t message[2];
    if (!ble_is_authenticated_conn(conn)) {
        return BT_GATT_ERR(BT_ATT_ERR_AUTHORIZATION);
    }
    diagnostics_get_init_message(message);
    return bt_gatt_attr_read(conn, attr, buf, len, offset,
                             message, sizeof(message));
}

static void on_le_param_updated(struct bt_conn *conn, uint16_t interval,
                                uint16_t latency, uint16_t timeout)
{
    ARG_UNUSED(conn);
    diag_record(DIAG_EV_BLE_PARAMS, interval,
                ((uint32_t)latency << 16) | timeout);
}

BT_CONN_CB_DEFINE(conn_callbacks) = {
    .le_param_updated = on_le_param_updated,
    .connected = on_connected,
    .disconnected = on_disconnected,
};

/** @brief Get a reference to the current connection.
 * @return A reference to the current connection, or NULL if not connected or notifications are not enabled.
 */
static struct bt_conn *get_authenticated_conn_ref(void)
{
    struct bt_conn *conn = NULL;
    k_mutex_lock(&conn_mutex, K_FOREVER);
    if (current_conn && current_conn_authenticated && notify_enabled) {
        conn = bt_conn_ref(current_conn);
    }
    k_mutex_unlock(&conn_mutex);
    return conn;
}

static struct bt_conn *get_battery_conn_ref(bool measurement)
{
    struct bt_conn *conn = NULL;

    k_mutex_lock(&conn_mutex, K_FOREVER);
    if (current_conn && current_conn_authenticated &&
        (measurement ? battery_measurement_notify_enabled :
                       battery_change_notify_enabled)) {
        conn = bt_conn_ref(current_conn);
    }
    k_mutex_unlock(&conn_mutex);
    return conn;
}

/**
 * GATT SERVICE DEFINITIONS
 */

// COMMANDS SERVICE
BT_GATT_SERVICE_DEFINE(joya_commands_svc,
    BT_GATT_PRIMARY_SERVICE(&joya_commands_svc_uuid),

    // TX: Notifications
    BT_GATT_CHARACTERISTIC(&joya_tx_uuid.uuid,
                           BT_GATT_CHRC_NOTIFY,
                           BT_GATT_PERM_NONE,
                           NULL, NULL, NULL),

    BT_GATT_CCC(on_ccc_changed,
                BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),

    // RX: Write and Write Without Response
    BT_GATT_CHARACTERISTIC(&joya_rx_uuid.uuid,
                           BT_GATT_CHRC_WRITE | BT_GATT_CHRC_WRITE_WITHOUT_RESP,
                           BT_GATT_PERM_WRITE,
                           NULL, on_rx_write, NULL)
);


// AUTHENTICATION SERVICE
BT_GATT_SERVICE_DEFINE(joya_auth_svc,
    BT_GATT_PRIMARY_SERVICE(&joya_auth_svc_uuid),

    // AUTH RX: Write and Write Without Response
    BT_GATT_CHARACTERISTIC(&joya_rx_auth_uuid.uuid,
                           BT_GATT_CHRC_WRITE | BT_GATT_CHRC_WRITE_WITHOUT_RESP,
                           BT_GATT_PERM_WRITE,
                           NULL, on_rx_auth_write, NULL)
);

// CONFIGURATION SERVICE
BT_GATT_SERVICE_DEFINE(joya_config_svc,
    BT_GATT_PRIMARY_SERVICE(&joya_config_svc_uuid),

    // Device Name: Read / Write
    BT_GATT_CHARACTERISTIC(&joya_name_uuid.uuid,
                           BT_GATT_CHRC_READ | BT_GATT_CHRC_WRITE,
                           BT_GATT_PERM_READ | BT_GATT_PERM_WRITE,
                           on_name_read, on_name_write, NULL),
    BT_GATT_CHARACTERISTIC(&joya_diagnostics_uuid.uuid,
                           BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
                           BT_GATT_PERM_READ,
                           on_diagnostics_read, NULL, NULL),
    BT_GATT_CCC(on_diagnostics_ccc_changed,
                BT_GATT_PERM_READ | BT_GATT_PERM_WRITE)
);

// BATTERY SERVICE
BT_GATT_SERVICE_DEFINE(joya_battery_svc,
    BT_GATT_PRIMARY_SERVICE(&joya_battery_svc_uuid),
    BT_GATT_CHARACTERISTIC(&joya_battery_change_uuid.uuid,
                           BT_GATT_CHRC_NOTIFY, BT_GATT_PERM_NONE,
                           NULL, NULL, NULL),
    BT_GATT_CCC(on_battery_change_ccc_changed,
                BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
    BT_GATT_CHARACTERISTIC(&joya_battery_measurement_uuid.uuid,
                           BT_GATT_CHRC_NOTIFY, BT_GATT_PERM_NONE,
                           NULL, NULL, NULL),
    BT_GATT_CCC(on_battery_measurement_ccc_changed,
                BT_GATT_PERM_READ | BT_GATT_PERM_WRITE)
);

/** @brief Defines the advertising data for the Joya device.
 * General Discoverable Mode and BR/EDR not supported (LE only) 
 */
static const struct bt_data ad[] = {
    BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
};

/**
 * @brief Sends a command notification to the mobile app.
 * @param data Payload to send.
 * @param len Payload length.
 * @return 0 on success, or a negative error code on failure.
 */
static int ble_send_notify(struct bt_conn *conn, const uint8_t *data, uint16_t len){
	const struct bt_gatt_attr *attr;
	int err;

	attr = bt_gatt_find_by_uuid(joya_commands_svc.attrs,
                           joya_commands_svc.attr_count,
                           &joya_tx_uuid.uuid);
	if (!attr) {
		return -EINVAL;
	}

	err = bt_gatt_notify(conn, attr, data, len);

	return err;
}


/** 
 * PUBLIC API
 */

int ble_driver_init(void) {
    k_work_init_delayable(&reconnect_adv_work, reconnect_adv_work_handler);
    int err = ota_access_init();
    if (err) {
        return err;
    }
    err = bt_enable(NULL);
    if (err) {
        return err;
    }

    err = bt_le_ext_adv_create(&ibeacon_adv_param, NULL, &ibeacon_adv);
    if (err) {
        return err;
    }
    err = bt_le_ext_adv_set_data(ibeacon_adv, connection_ibeacon_ad,
                                  ARRAY_SIZE(connection_ibeacon_ad), NULL, 0);
    if (err) {
        (void)bt_le_ext_adv_delete(ibeacon_adv);
        ibeacon_adv = NULL;
        return err;
    }
    
    return 0;
}

bool ble_is_current_conn(struct bt_conn *conn)
{
    bool valid;
    k_mutex_lock(&conn_mutex, K_FOREVER);
    valid = conn && current_conn == conn;
    k_mutex_unlock(&conn_mutex);
    return valid;
}

bool ble_has_connection(void)
{
    bool connected;
    k_mutex_lock(&conn_mutex, K_FOREVER);
    connected = current_conn != NULL;
    k_mutex_unlock(&conn_mutex);
    return connected;
}

bool ble_is_authenticated_conn(struct bt_conn *conn)
{
    bool valid;
    k_mutex_lock(&conn_mutex, K_FOREVER);
    valid = conn && current_conn == conn && current_conn_authenticated;
    k_mutex_unlock(&conn_mutex);
    return valid;
}

bool ble_mark_authenticated_conn(struct bt_conn *conn)
{
    bool valid;
    k_mutex_lock(&conn_mutex, K_FOREVER);
    valid = conn && current_conn == conn;
    if (valid) {
        current_conn_authenticated = true;
        diag_record(DIAG_EV_AUTH, 1, 0);
    }
    k_mutex_unlock(&conn_mutex);
    if (valid) {
        diagnostics_request_init_notification();
    }
    return valid;
}

bool ble_commands_subscribed_for_conn(struct bt_conn *conn)
{
    bool ready;
    k_mutex_lock(&conn_mutex, K_FOREVER);
    ready = conn && current_conn == conn && notify_enabled;
    k_mutex_unlock(&conn_mutex);
    return ready && bt_gatt_is_subscribed(conn, &joya_commands_svc.attrs[2],
                                          BT_GATT_CCC_NOTIFY);
}

uint32_t ble_diagnostics_session(void)
{
    uint32_t session = 0;
    if (k_mutex_lock(&conn_mutex, K_NO_WAIT) != 0) {
        return 0;
    }
    if (current_conn && current_conn_authenticated && diagnostics_notify_enabled) {
        session = diagnostics_session_epoch;
    }
    k_mutex_unlock(&conn_mutex);
    return session;
}

int ble_diagnostics_notify_for_session(uint32_t session,
                                       const uint8_t *data, uint16_t len)
{
    struct bt_conn *conn = NULL;
    if (k_mutex_lock(&conn_mutex, K_NO_WAIT) != 0) {
        return -EAGAIN;
    }
    if (session != 0 && session == diagnostics_session_epoch && current_conn &&
        current_conn_authenticated && diagnostics_notify_enabled) {
        conn = bt_conn_ref(current_conn);
    }
    k_mutex_unlock(&conn_mutex);
    if (!conn) {
        return -ENOTCONN;
    }
    const struct bt_gatt_attr *attr = bt_gatt_find_by_uuid(
        joya_config_svc.attrs, joya_config_svc.attr_count,
        &joya_diagnostics_uuid.uuid);
    int err = attr ? bt_gatt_notify(conn, attr, data, len) : -ENOENT;
    if (err) diag_record(DIAG_EV_GATT_ERROR, 3, (uint32_t)err);
    bt_conn_unref(conn);
    return err;
}

int ble_start_setup_advertising(bool is_new_connection, bool reset_progression)
{
    int err;
    struct bt_le_adv_param param = joya_adv_param;

    if (!is_new_connection && reset_progression) {
        /* Keep the pulse time if this start fails and the FSM retries. */
        atomic_set(&disconnected_at_ms, (atomic_val_t)k_uptime_get_32());
        atomic_set(&disconnected_at_valid, 1);
    }

    (void)k_work_cancel_delayable(&reconnect_adv_work);
    atomic_clear(&reconnect_adv_enabled);
    atomic_clear(&reconnect_adv_recovering);
    reconnect_adv_retry_ms = 5000;
    if (!is_new_connection && atomic_get(&disconnected_at_valid) &&
        !emergency_phase_needs_notification(storage_get_emergency_phase())) {
        reconnect_adv_stage = reconnect_stage_for_elapsed(
            k_uptime_get_32() - (uint32_t)atomic_get(&disconnected_at_ms));
        param = reconnect_adv_param(reconnect_adv_stage);
    } else {
        reconnect_adv_stage = 0;
    }

    (void)ibeacon_stop();
    err = bt_le_adv_stop();
    if (err < 0 && err != -EALREADY) {
        diagnostics_report_error(DIAG_ERROR_BLE);
        diag_record(DIAG_EV_ADV, 2, (uint32_t)err);
        // TODO: Handle advertising stop failure
        return err;
    }
    atomic_clear(&connectable_adv_running);

    // Select advertising name
    if (is_new_connection) {
        err = bt_set_name(JOYA_ADV_NAME_SETUP);
    } else {
        err = bt_set_name(storage_get_name());
    }

    if (err < 0) {
        diagnostics_report_error(DIAG_ERROR_BLE);
        diag_record(DIAG_EV_ADV, 3, (uint32_t)err);
        return err;
    }

    err = bt_le_adv_start(&param,
                          ad, ARRAY_SIZE(ad),
                          NULL, 0);

    if (err < 0) {
        diagnostics_report_error(DIAG_ERROR_BLE);
        diag_record(DIAG_EV_ADV, 1, (uint32_t)err);
        return err;
    }
    diag_record(DIAG_EV_ADV, 1, 0);

    atomic_set(&connectable_adv_running, 1);
    if (ble_has_connection()) {
        atomic_clear(&connectable_adv_running);
    }
    if (!is_new_connection) {
        atomic_set(&reconnect_adv_enabled, 1);
        schedule_reconnect_adv_stage();
    }
    return 0;
}

int ble_update_reconnect_advertising(void)
{
    if (!atomic_get(&disconnected_at_valid) ||
        !atomic_get(&reconnect_adv_enabled) ||
        ble_has_connection()) {
        return 0;
    }

    uint8_t stage = emergency_phase_needs_notification(
        storage_get_emergency_phase()) ? 0 : reconnect_stage_for_elapsed(
            k_uptime_get_32() - (uint32_t)atomic_get(&disconnected_at_ms));
    if (atomic_get(&reconnect_adv_recovering)) {
        struct bt_le_adv_param param = reconnect_adv_param(stage);
        int err = bt_le_adv_start(&param, ad, ARRAY_SIZE(ad), NULL, 0);
        if (err < 0) {
            diagnostics_report_error(DIAG_ERROR_BLE);
            diag_record(DIAG_EV_ADV, 1, (uint32_t)err);
            if (atomic_get(&reconnect_adv_enabled) && !ble_has_connection()) {
                (void)k_work_reschedule(&reconnect_adv_work,
                                        K_MSEC(reconnect_adv_retry_ms));
                reconnect_adv_retry_ms = MIN(reconnect_adv_retry_ms * 2, 60000U);
            }
            return 0;
        }
        atomic_clear(&reconnect_adv_recovering);
        reconnect_adv_retry_ms = 5000;
        atomic_set(&connectable_adv_running, 1);
        if (ble_has_connection()) {
            atomic_clear(&connectable_adv_running);
        }
        reconnect_adv_stage = stage;
        schedule_reconnect_adv_stage();
        return 0;
    }

    if (!atomic_get(&connectable_adv_running)) {
        return 0;
    }
    if (stage == reconnect_adv_stage) {
        schedule_reconnect_adv_stage();
        return 0;
    }

    struct bt_le_adv_param param = reconnect_adv_param(stage);
    int err = bt_le_adv_stop();
    if (err < 0) {
        diagnostics_report_error(DIAG_ERROR_BLE);
        diag_record(DIAG_EV_ADV, 2, (uint32_t)err);
        (void)k_work_reschedule(&reconnect_adv_work, K_SECONDS(5));
        return 0;
    }
    atomic_clear(&connectable_adv_running);
    err = bt_le_adv_start(&param, ad, ARRAY_SIZE(ad), NULL, 0);
    if (err < 0) {
        diagnostics_report_error(DIAG_ERROR_BLE);
        diag_record(DIAG_EV_ADV, 1, (uint32_t)err);
        atomic_set(&reconnect_adv_recovering, 1);
        if (atomic_get(&reconnect_adv_enabled) && !ble_has_connection()) {
            (void)k_work_reschedule(&reconnect_adv_work,
                                    K_MSEC(reconnect_adv_retry_ms));
        }
        return 0;
    }
    atomic_set(&connectable_adv_running, 1);
    if (ble_has_connection()) {
        atomic_clear(&connectable_adv_running);
    }
    reconnect_adv_stage = stage;
    schedule_reconnect_adv_stage();
    return 0;
}


int ble_stop_advertising(void) {
    (void)k_work_cancel_delayable(&reconnect_adv_work);
    atomic_clear(&reconnect_adv_enabled);
    atomic_clear(&reconnect_adv_recovering);
    (void)ibeacon_stop();
    int err = bt_le_adv_stop();
    if (err == 0 || err == -EALREADY) {
        atomic_clear(&connectable_adv_running);
    } else {
        diagnostics_report_error(DIAG_ERROR_BLE);
    }
    diag_record(DIAG_EV_ADV, 2, (uint32_t)err);
    return err;
}


int ble_send_event_for_conn(struct bt_conn *conn, uint8_t event_byte)
{
    struct bt_conn *send_conn = NULL;
    k_mutex_lock(&conn_mutex, K_FOREVER);
    if (conn && current_conn == conn && notify_enabled) {
        send_conn = bt_conn_ref(conn);
    }
    k_mutex_unlock(&conn_mutex);
    if (!send_conn) {
        if (event_byte != COMMAND_ROUTINE && event_byte != COMMAND_EMERGENCY &&
            event_byte != COMMAND_ACK)
            diag_record(DIAG_EV_COMMAND_TX, event_byte, (uint32_t)-ENOTCONN);
        return -ENOTCONN;
    }
    int ret = ble_send_notify(send_conn, &event_byte, sizeof(event_byte));
    if (ret < 0) {
        diagnostics_report_error(DIAG_ERROR_BLE);
        if (event_byte != COMMAND_ROUTINE && event_byte != COMMAND_EMERGENCY &&
            event_byte != COMMAND_ACK)
            diag_record(DIAG_EV_GATT_ERROR, 0, (uint32_t)ret);
    }
    if (event_byte != COMMAND_ROUTINE && event_byte != COMMAND_EMERGENCY &&
            event_byte != COMMAND_ACK)
        diag_record(DIAG_EV_COMMAND_TX, event_byte, (uint32_t)ret);
    bt_conn_unref(send_conn);
    return ret;
}

int ble_send_event_authenticated(uint8_t event_byte)
{
    return ble_send_payload_authenticated(&event_byte, sizeof(event_byte));
}

int ble_send_payload_authenticated(const uint8_t *data, uint16_t len)
{
    struct bt_conn *conn = get_authenticated_conn_ref();
    if (!conn) {
        if (len == 1 && data[0] != COMMAND_ROUTINE && data[0] != COMMAND_EMERGENCY &&
            data[0] != COMMAND_ACK)
            diag_record(DIAG_EV_COMMAND_TX, data[0], (uint32_t)-ENOTCONN);
        return -ENOTCONN;
    }
    int ret = ble_send_notify(conn, data, len);
    if (ret < 0) {
        diagnostics_report_error(DIAG_ERROR_BLE);
    }
    if (len == 1 && data[0] != COMMAND_ROUTINE && data[0] != COMMAND_EMERGENCY &&
            data[0] != COMMAND_ACK)
        diag_record(DIAG_EV_COMMAND_TX, data[0], (uint32_t)ret);
    bt_conn_unref(conn);
    return ret;
}

static int ble_send_battery_value(int32_t value, bool measurement)
{
    struct bt_conn *conn;
    const struct bt_uuid *uuid = measurement ? &joya_battery_measurement_uuid.uuid :
                                               &joya_battery_change_uuid.uuid;
    const struct bt_gatt_attr *attr;
    uint8_t payload[2];
    size_t payload_len;
    int err;

    if (measurement ? (value < 0 || value > UINT16_MAX) :
                      (value < 0 || value > 2)) {
        return -EINVAL;
    }
    payload[0] = (uint8_t)value;
    payload_len = 1;
    if (measurement) {
        payload[1] = (uint8_t)((uint32_t)value >> 8);
        payload_len = 2;
    }
    if (get_current_state() != STATE_AUTHENTICATED) {
        return -EACCES;
    }
    conn = get_battery_conn_ref(measurement);
    if (!conn) {
        return -ENOTCONN;
    }

    attr = bt_gatt_find_by_uuid(joya_battery_svc.attrs,
                                joya_battery_svc.attr_count, uuid);
    err = attr ? bt_gatt_notify(conn, attr, payload, payload_len) : -EINVAL;
    if (err) diag_record(DIAG_EV_GATT_ERROR, measurement ? 2 : 1, (uint32_t)err);
    bt_conn_unref(conn);
    return err;
}

int ble_send_battery_change(uint8_t level)
{
    return ble_send_battery_value(level, false);
}

int ble_send_battery_measurement(int32_t voltage_mv)
{
    return ble_send_battery_value(voltage_mv, true);
}


int ble_disconnect(void) {
    int err = 0;
    int adv_err;
    struct bt_conn *conn = NULL;

    k_mutex_lock(&conn_mutex, K_FOREVER);

    if(current_conn) {
        conn = bt_conn_ref(current_conn);
    }
    
    k_mutex_unlock(&conn_mutex);

    if (conn) {
        err = bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
        diag_record(DIAG_EV_BLE_DISCONNECT_REQUEST, 1, (uint32_t)err);
        bt_conn_unref(conn);

        if (err) {
            // (improvement): decide what to do if disconnection fails (e.g., retry, log error, etc.)
        }

        /*
        * bt_conn_disconnect() only starts the disconnection procedure.
        * The registered disconnected callback is called when the link is actually
        * terminated; current_conn is released and cleared there.
        */
    }

    adv_err = ble_stop_advertising();
    if (adv_err == -EALREADY) {
        // Advertising was already stopped, which is fine
        adv_err = 0;
    } else if (adv_err) {
        // (improvement): decide what to do if stopping advertising fails (e.g., retry, log error, etc.)
    }

    return err ? err : adv_err;
}

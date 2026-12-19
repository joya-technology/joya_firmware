#ifndef JOYA_DIAG_HISTORY_H
#define JOYA_DIAG_HISTORY_H

#include <stddef.h>
#include <stdint.h>
#include <zephyr/toolchain.h>

/* Wire/storage layout. All multi-byte fields are native endian until exported. */
typedef struct {
    uint32_t seq;
    uint32_t uptime_ms;
    uint16_t event_id;
    uint16_t battery_mv;
    uint8_t fsm_state;
    uint8_t context;
    uint16_t arg16;
    uint32_t arg32;
} diag_record_t;
_Static_assert(sizeof(diag_record_t) == 20, "diagnostic record must be 20 bytes");

#define DIAG_BATTERY_UNKNOWN UINT16_MAX
#define DIAG_STATE_UNKNOWN UINT8_MAX
#define DIAG_CTX_ROUTINE     0x01u
#define DIAG_CTX_EMERGENCY   0x02u
#define DIAG_CTX_AUTH        0x04u
#define DIAG_CTX_SUSPENDED   0x08u
#define DIAG_CTX_BAT_SHIFT   4u /* 0 unknown, 1 normal, 2 low, 3 critical */

/* Stable event numbers; arg semantics are documented in docs/diagnostico/DIAGNOSTICS.md. */
enum diag_event_id {
    DIAG_EV_BOOT = 1, DIAG_EV_RESET_CAUSE = 2, DIAG_EV_INIT_FAIL = 3,
    DIAG_EV_WDT_STALL = 4, DIAG_EV_REBOOT = 5,
    DIAG_EV_BLE_CONNECTED = 16, DIAG_EV_BLE_DISCONNECTED = 17,
    DIAG_EV_BLE_DISCONNECT_REQUEST = 18, DIAG_EV_BLE_PARAMS = 19,
    DIAG_EV_AUTH = 20, DIAG_EV_ADV = 21, DIAG_EV_IBEACON = 22,
    DIAG_EV_GATT_ERROR = 23,
    DIAG_EV_FSM_TRANSITION = 32, DIAG_EV_BUTTON = 33,
    DIAG_EV_COMMAND_RX = 34, DIAG_EV_COMMAND_TX = 35,
    DIAG_EV_ROUTINE = 36, DIAG_EV_EMERGENCY = 37,
    DIAG_EV_QUEUE_DROP = 38, DIAG_EV_RETRY_FIRST = 39,
    DIAG_EV_RETRY_CHANGE = 40, DIAG_EV_RETRY_SUMMARY = 41,
    DIAG_EV_RETRY_END = 42, DIAG_EV_SUSPEND = 43,
    DIAG_EV_BUTTON_PRESS = 44, DIAG_EV_BUTTON_RELEASE = 45,
    DIAG_EV_HAPTIC = 48, DIAG_EV_I2C = 49, DIAG_EV_ADC = 50,
    DIAG_EV_BATTERY_LEVEL = 51, DIAG_EV_BATTERY_SAMPLE = 52,
    DIAG_EV_HAPTIC_START = 53, DIAG_EV_HAPTIC_END = 54,
    DIAG_EV_STORAGE = 64, DIAG_EV_SMP = 65, DIAG_EV_OTA = 66,
    DIAG_EV_TIME_SYNC = 67
};

/* HAPTIC_START/END arg16 low byte: pattern id, or 0x80 | library effect id.
 * HAPTIC_END arg16 high byte: diag_haptic_result; arg32: duration in ms. */
enum diag_haptic_result {
    DIAG_HAPTIC_OK = 0, DIAG_HAPTIC_INTERRUPTED = 1,
    DIAG_HAPTIC_I2C_ERROR = 2, DIAG_HAPTIC_TIMEOUT = 3,
    DIAG_HAPTIC_STOP_ERROR = 4
};

enum diag_retry_stream { DIAG_RETRY_EMERGENCY, DIAG_RETRY_ROUTINE,
                         DIAG_RETRY_AUTH, DIAG_RETRY_I2C, DIAG_RETRY_ADC,
                         DIAG_RETRY_STREAM_COUNT };
enum diag_retry_end { DIAG_END_ACK = 1, DIAG_END_CANCEL = 2,
                      DIAG_END_DISCONNECT = 3, DIAG_END_STATE = 4 };

typedef struct { uint32_t first; uint32_t next; uint32_t overwritten; } diag_range_t;

#ifdef CONFIG_JOYA_DIAG_HISTORY
void diag_history_init(uint32_t resetreas, uint32_t version);
void diag_record(uint16_t event_id, uint16_t arg16, uint32_t arg32);
void diag_record_at(uint16_t event_id, uint16_t arg16, uint32_t arg32,
                    uint32_t uptime_ms);
void diag_set_snapshot(uint8_t state, uint8_t context);
void diag_set_battery_mv(uint16_t mv);
uint32_t diag_boot_id(void);
void diag_history_reset(void);
size_t diag_snapshot_recent(diag_record_t *out, size_t capacity, uint32_t *id);
void diag_get_range(diag_range_t *out);
int diag_read(uint32_t seq, diag_record_t *out);
size_t diag_read_many(uint32_t from, diag_record_t *out, size_t capacity,
                      uint32_t *next);
void diag_discard_through(uint32_t seq);
void diag_retry_attempt(enum diag_retry_stream stream, uint8_t command, int result);
void diag_retry_end(enum diag_retry_stream stream, enum diag_retry_end reason);
#else
static inline void diag_history_init(uint32_t a, uint32_t b) { (void)a; (void)b; }
static inline void diag_record(uint16_t a, uint16_t b, uint32_t c) { (void)a; (void)b; (void)c; }
static inline void diag_record_at(uint16_t a, uint16_t b, uint32_t c, uint32_t d) { (void)a; (void)b; (void)c; (void)d; }
static inline void diag_set_snapshot(uint8_t a, uint8_t b) { (void)a; (void)b; }
static inline void diag_set_battery_mv(uint16_t a) { (void)a; }
static inline uint32_t diag_boot_id(void) { return 0; }
static inline void diag_history_reset(void) {}
static inline size_t diag_snapshot_recent(diag_record_t *a, size_t b, uint32_t *c)
{ (void)a; (void)b; *c = 0; return 0; }
static inline void diag_get_range(diag_range_t *a) { a->first = a->next = a->overwritten = 0; }
static inline int diag_read(uint32_t a, diag_record_t *b) { (void)a; (void)b; return -1; }
static inline size_t diag_read_many(uint32_t a, diag_record_t *b, size_t c, uint32_t *d) { (void)b; (void)c; *d = a; return 0; }
static inline void diag_discard_through(uint32_t a) { (void)a; }
static inline void diag_retry_attempt(enum diag_retry_stream a, uint8_t b, int c) { (void)a; (void)b; (void)c; }
static inline void diag_retry_end(enum diag_retry_stream a, enum diag_retry_end b) { (void)a; (void)b; }
#endif
#endif

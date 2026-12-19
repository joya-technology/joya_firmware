#include "haptics.h"
#include "haptics_test_indicator.h"
#include "diagnostics.h"
#include "diag_history.h"
#include <zephyr/pm/device.h>
#include <zephyr/sys/atomic.h>

#define HAPTIC_NODE DT_PATH(zephyr_user)

#if !DT_NODE_EXISTS(HAPTIC_NODE)
#error "Missing /zephyr,user node in overlay"
#endif

#if !DT_NODE_HAS_PROP(HAPTIC_NODE, haptic_en_gpios)
#error "Missing haptic_en_gpios property in /zephyr,user"
#endif

static const struct gpio_dt_spec haptic_en =
	GPIO_DT_SPEC_GET(HAPTIC_NODE, haptic_en_gpios);

static const struct device *haptic_i2c =
	DEVICE_DT_GET(DT_NODELABEL(i2c0));


/* ============================================================
 * Internal state
 * ============================================================ */

struct haptic_step {
	uint16_t duration_ms;
	uint8_t amplitude;
};

static uint16_t drv2605_addr;
static bool haptics_ready;
static bool haptic_enabled;
static atomic_t haptics_allowed = ATOMIC_INIT(0);

static enum haptics_pattern active_pattern = HAPTICS_PATTERN_NONE;
static size_t active_step_index;
static void (*pattern_completion)(void);

static void haptics_pattern_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(haptics_pattern_work, haptics_pattern_work_handler);
static void haptics_effect_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(haptics_effect_work, haptics_effect_work_handler);
static struct k_work_sync pattern_work_sync;
static struct k_work_sync effect_work_sync;
static uint16_t effect_poll_count;
static uint8_t history_haptic_tag;
static uint32_t history_haptic_start_ms;
static bool history_haptic_active;
static void haptics_diagnostic_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(haptics_diagnostic_work,
                               haptics_diagnostic_work_handler);
static struct k_work_sync diagnostic_work_sync;
static atomic_t diagnostic_active = ATOMIC_INIT(0);
static bool diagnostic_started;
static int64_t diagnostic_deadline_ms;
static uint32_t diagnostic_session;
static haptics_diagnostic_callback_t diagnostic_callback;
#define HAPTICS_DIAGNOSTIC_TIMEOUT_MS 2500
static int drv2605_wake(void);
/*
static const struct haptic_step pattern_setup_mode[] = {
	{ 80,  55 },
	{ 80,  75 },
	{ 80,  95 },
	{ 120, 115 },
	{ 180, 0   },
};
*/
// struct haptic_step = [duration_ms, amplitude]
static const struct haptic_step pattern_setup_mode[] = {
	{ 700,  HAPTIC_RTP_INTENSITY},
	{ 100, 0 },
};

static const struct haptic_step pattern_ack_connection[] = {
	{ 200, HAPTIC_RTP_INTENSITY},
	{ 100, 0},
	{ 200, HAPTIC_RTP_INTENSITY},
	{ 100, 0},
	{ 200, HAPTIC_RTP_INTENSITY},
	{ 100, 0},
};

static const struct haptic_step pattern_routine[] = {
	{ 200,  HAPTIC_RTP_INTENSITY},
	{ 100,  0   },
};

static const struct haptic_step pattern_friend_msg[] = {
	{ 200, HAPTIC_RTP_INTENSITY},
	{ 100, 0  },
};

static const struct haptic_step pattern_emergency[] = {
	{ 2000, HAPTIC_RTP_INTENSITY},
	{ 100, 0 },
};

static const struct haptic_step pattern_friend_emergency[] = {
    { 200, HAPTIC_RTP_INTENSITY}, 
	{ 100, 0 },
    { 200, HAPTIC_RTP_INTENSITY}, 
	{ 350, 0 },
    { 200, HAPTIC_RTP_INTENSITY}, 
	{ 100, 0 },
    { 200, HAPTIC_RTP_INTENSITY}, 
	{ 350, 0 },
	{ 200, HAPTIC_RTP_INTENSITY}, 
	{ 100, 0 },
    { 200, HAPTIC_RTP_INTENSITY}, 
	{ 100, 0 },
};

static const struct haptic_step pattern_factory_reset[] = {
	{ 200, HAPTIC_RTP_INTENSITY},
	{ 100, 0},
	{ 200, HAPTIC_RTP_INTENSITY},
	{ 100, 0},
	{ 200, HAPTIC_RTP_INTENSITY},
	{ 100, 0},
};

static const struct haptic_step pattern_suspend[] = {
	{ 200, HAPTIC_RTP_INTENSITY},
	{ 100, 0},
	{ 700, HAPTIC_RTP_INTENSITY},
	{ 100, 0},
	{ 200, HAPTIC_RTP_INTENSITY},
	{ 100, 0},
};


/**
 * @brief Write one byte to a DRV2605 register.
 * @param reg Register address to write.
 * @param value Value to write into the register.
 * @return 0 on success, or a negative error code on failure.
 */
static int drv2605_write_reg(uint8_t reg, uint8_t value)
{
	// Create a buffer containing the register address followed by the value to write
	uint8_t data[2] = { reg, value };
	int err = i2c_write(haptic_i2c, data, sizeof(data), drv2605_addr);
	if (err < 0) {
		diagnostics_report_error(DIAG_ERROR_I2C);
		diag_retry_attempt(DIAG_RETRY_I2C, reg, err);
	}
	if (err == 0) diag_retry_end(DIAG_RETRY_I2C, DIAG_END_STATE);
	return err;
}

/**
 * @brief Read one byte from a DRV2605 register.
 * @param reg Register address to read.
 * @param value Output buffer for the register value.
 * @return 0 on success, or a negative error code on failure.
 */
static int drv2605_read_reg(uint8_t reg, uint8_t *value)
{
	int err = i2c_reg_read_byte(haptic_i2c, drv2605_addr, reg, value);
	if (err < 0) {
		diagnostics_report_error(DIAG_ERROR_I2C);
		diag_retry_attempt(DIAG_RETRY_I2C, reg | 0x80u, err);
	}
	if (err == 0) diag_retry_end(DIAG_RETRY_I2C, DIAG_END_STATE);
	return err;
}

/**
 * @brief Check whether a DRV2605 responds at an I2C address.
 * @param addr I2C address to probe.
 * @return 0 if the status register was read, or a negative error code on failure.
 */
static int drv2605_probe_addr(uint16_t addr)
{
	uint8_t status;

	return i2c_reg_read_byte(haptic_i2c, addr, DRV2605_REG_STATUS, &status);
}

/**
 * @brief Set the DRV2605 to real-time playback mode and apply an amplitude.
 * @param amplitude Real-time playback amplitude to apply.
 * @return 0 on success, or a negative error code on failure.
 */
static int drv2605_set_rtp(uint8_t amplitude)
{
	int err;

	// Set the DRV2605 to real-time playback mode
	err = drv2605_write_reg(DRV2605_REG_MODE, DRV2605_MODE_RTP);
	if (err < 0) {
		return err;
	}

	// Write the amplitude to the RTP_INPUT register
	err = drv2605_write_reg(DRV2605_REG_RTP_INPUT, amplitude);
	if (err < 0) {
		return err;
	}

	return 0;
}

static bool i2c_suspended = false;

static int haptics_i2c_suspend(void)
{
    if (i2c_suspended) {
        return 0;
    }

    int err = pm_device_action_run(haptic_i2c, PM_DEVICE_ACTION_SUSPEND);

    if (err == 0) {
        i2c_suspended = true;
    }

    return err;
}

static int haptics_i2c_resume(void)
{
    if (!i2c_suspended) {
        return 0;
    }

    int err = pm_device_action_run(haptic_i2c,PM_DEVICE_ACTION_RESUME);

    if (err == 0) {
        i2c_suspended = false;
    }

    return err;
}

/**
 * @brief Stop real-time playback and reset the active pattern state.
 */
static int drv2605_idle(void)
{
	int err = 0;
	int result;

	if (haptic_enabled) {
		result = drv2605_write_reg(DRV2605_REG_RTP_INPUT, HAPTIC_RTP_OFF);
		if (result < 0) err = result;
		result = drv2605_write_reg(DRV2605_REG_MODE, DRV2605_MODE_STANDBY);
		if (result < 0 && err == 0) err = result;
		result = gpio_pin_set_dt(&haptic_en, 0);
		if (result < 0 && err == 0) err = result;
		haptic_enabled = false;
	}

	// Reset the active pattern state
	active_pattern = HAPTICS_PATTERN_NONE;
	active_step_index = 0;

	result = haptics_i2c_suspend();
	return err < 0 ? err : result;
}

static void history_haptic_start(uint8_t tag, uint32_t start_ms)
{
	history_haptic_tag = tag;
	history_haptic_start_ms = start_ms;
	history_haptic_active = true;
	diag_record_at(DIAG_EV_HAPTIC_START, tag, 0,
		       history_haptic_start_ms);
}

static void history_haptic_end(enum diag_haptic_result result, int idle_result)
{
	if (!history_haptic_active) {
		return;
	}
	uint32_t end_ms = k_uptime_get_32();
	if (idle_result < 0) {
		result = DIAG_HAPTIC_STOP_ERROR;
	}
	diag_record_at(DIAG_EV_HAPTIC_END,
		       history_haptic_tag | ((uint16_t)result << 8),
		       end_ms - history_haptic_start_ms, end_ms);
	history_haptic_active = false;
}

static int haptics_diagnostic_restore(void)
{
	int err = 0;
	int ret;

	if (haptic_enabled) {
		/* Restore the normal RTP path with zero drive before standby. */
		ret = drv2605_write_reg(DRV2605_REG_GO, 0);
		if (ret < 0) err = ret;
		ret = drv2605_write_reg(DRV2605_REG_MODE, DRV2605_MODE_RTP);
		if (ret < 0 && err == 0) err = ret;
		ret = drv2605_write_reg(DRV2605_REG_RTP_INPUT, HAPTIC_RTP_OFF);
		if (ret < 0 && err == 0) err = ret;
	}
	ret = drv2605_idle();
	return err < 0 ? err : ret;
}

static void haptics_diagnostic_finish(uint8_t result, uint8_t status)
{
	if (haptics_diagnostic_restore() < 0) {
		result = HAPTICS_DIAG_I2C;
	}
	diag_record(DIAG_EV_HAPTIC, result, status);
	if (atomic_get(&diagnostic_active) && diagnostic_callback) {
		diagnostic_callback(diagnostic_session, result, status);
	}
	atomic_clear(&diagnostic_active);
	diagnostic_started = false;
}

static void haptics_diagnostic_work_handler(struct k_work *work)
{
	uint8_t value;
	int err;

	ARG_UNUSED(work);
	if (!atomic_get(&diagnostic_active)) {
		return;
	}
	if (!diagnostic_started) {
		if (!haptics_ready && haptics_init() < 0) {
			haptics_diagnostic_finish(HAPTICS_DIAG_I2C, 0xFF);
			return;
		}
		err = drv2605_wake();
		if (err < 0) {
			haptics_diagnostic_finish(err == -EACCES ? HAPTICS_DIAG_BUSY :
							     HAPTICS_DIAG_I2C, 0xFF);
			return;
		}
		/* STATUS has read-to-clear flags; discard any older result. */
		if (drv2605_read_reg(DRV2605_REG_STATUS, &value) < 0 ||
		    drv2605_write_reg(DRV2605_REG_MODE,
					   DRV2605_MODE_DIAGNOSTIC) < 0 ||
		    drv2605_write_reg(DRV2605_REG_GO, 1) < 0) {
			haptics_diagnostic_finish(HAPTICS_DIAG_I2C, 0xFF);
			return;
		}
		diagnostic_started = true;
		diagnostic_deadline_ms = k_uptime_get() +
					 HAPTICS_DIAGNOSTIC_TIMEOUT_MS;
	} else {
		if (drv2605_read_reg(DRV2605_REG_GO, &value) < 0) {
			haptics_diagnostic_finish(HAPTICS_DIAG_I2C, 0xFF);
			return;
		}
		if ((value & 1U) == 0U) {
			if (drv2605_read_reg(DRV2605_REG_STATUS, &value) < 0) {
				haptics_diagnostic_finish(HAPTICS_DIAG_I2C, 0xFF);
			} else {
				uint8_t result = (value & (BIT(3) | BIT(0))) ?
					HAPTICS_DIAG_ACTUATOR :
					(value & BIT(1)) ? HAPTICS_DIAG_OVER_TEMP :
					HAPTICS_DIAG_OK;
				haptics_diagnostic_finish(result, value);
			}
			return;
		}
		if (k_uptime_get() >= diagnostic_deadline_ms) {
			haptics_diagnostic_finish(HAPTICS_DIAG_TIMEOUT, 0xFF);
			return;
		}
	}
	if (k_work_reschedule(&haptics_diagnostic_work, K_MSEC(10)) < 0) {
		haptics_diagnostic_finish(HAPTICS_DIAG_BUSY, 0xFF);
	}
}

static int drv2605_wake(void)
{
    int err;

    if (!atomic_get(&haptics_allowed)) {
        return -EACCES;
    }

    if (haptic_enabled) {
        return 0;
    }

    err = haptics_i2c_resume();
    if (err < 0) {
        return err;
    }

    err = gpio_pin_set_dt(&haptic_en, 1);
    if (err < 0) {
        return err;
    }

    haptic_enabled = true;
    k_msleep(10);

    /* Restore DRV configuration */
    err = drv2605_write_reg(DRV2605_REG_MODE,
                            DRV2605_MODE_INTERNAL_TRIGGER);

    if (err == 0) {
        err = drv2605_write_reg(DRV2605_REG_LIBRARY, 0x01);
    }

    if (err < 0) {
        (void)gpio_pin_set_dt(&haptic_en, 0);
        haptic_enabled = false;
    }

    return err;
}

/**
 * @brief Load and trigger an effect from the DRV2605 waveform library.
 * @param effect Waveform library effect identifier.
 * @return 0 on success, or a negative error code on failure.
 */
static int drv2605_play_effect(uint8_t effect)
{
	int err;

	// Load the effect into the first waveform sequence slot
	err = drv2605_write_reg(DRV2605_REG_WAVESEQ1, effect);
	if (err < 0) {
		return err;
	}

	// Indicate that there are no additional effects in the sequence
	err = drv2605_write_reg(DRV2605_REG_WAVESEQ2, 0x00);
	if (err < 0) {
		return err;
	}

	// Set the DRV2605 to internal trigger mode and start playback
	err = drv2605_write_reg(DRV2605_REG_MODE, DRV2605_MODE_INTERNAL_TRIGGER);
	if (err < 0) {
		return err;
	}

	// Trigger the effect by writing to the GO register
	err = drv2605_write_reg(DRV2605_REG_GO, 0x01);
	if (err < 0) {
		return err;
	}

	return 0;
}

/**
 * @brief Get the step sequence associated with a haptic pattern.
 * @param pattern Pattern whose sequence is requested.
 * @param step_count Output for the number of steps in the sequence.
 * @return Pointer to the step sequence, or NULL if the pattern is invalid or empty.
 */
static const struct haptic_step *get_pattern_steps(enum haptics_pattern pattern,
						   size_t *step_count)
{
	switch (pattern) {
	case HAPTICS_PATTERN_SETUP_MODE:
		*step_count = ARRAY_SIZE(pattern_setup_mode);
		return pattern_setup_mode;

	case HAPTICS_PATTERN_ROUTINE:
		*step_count = ARRAY_SIZE(pattern_routine);
		return pattern_routine;

	case HAPTICS_PATTERN_EMERGENCY:
		*step_count = ARRAY_SIZE(pattern_emergency);
		return pattern_emergency;

	case HAPTICS_PATTERN_FRIEND_MSG:
		*step_count = ARRAY_SIZE(pattern_friend_msg);
		return pattern_friend_msg;

	case HAPTICS_PATTERN_FRIEND_EMERGENCY:
		*step_count = ARRAY_SIZE(pattern_friend_emergency);
		return pattern_friend_emergency;

	case HAPTICS_PATTERN_ACK_CONNECTION:
		*step_count = ARRAY_SIZE(pattern_ack_connection);
		return pattern_ack_connection;

	case HAPTICS_PATTERN_FACTORY_RESET:
		*step_count = ARRAY_SIZE(pattern_factory_reset);
		return pattern_factory_reset;

	case HAPTICS_PATTERN_SUSPEND:
		*step_count = ARRAY_SIZE(pattern_suspend);
		return pattern_suspend;

	case HAPTICS_PATTERN_NONE:
	default:
		*step_count = 0;
		return NULL;
	}
}

/**
 * @brief Retrieve and advance to the next step of the active pattern.
 * @param amplitude Output for the amplitude of the next step.
 * @param duration_ms Output for the duration of the next step, in milliseconds.
 * @return true if a step was returned, or false if the pattern is complete.
 */
static bool get_next_step(uint8_t *amplitude, uint16_t *duration_ms)
{
	const struct haptic_step *steps;
	size_t step_count;

	steps = get_pattern_steps(active_pattern, &step_count);
	if (steps == NULL || active_step_index >= step_count) {
		return false;
	}

	*duration_ms = steps[active_step_index].duration_ms;
	*amplitude = steps[active_step_index].amplitude;

	active_step_index++;

	return true;
}

/**
 * @brief Execute one step of the active pattern and schedule the following step.
 * @param work Work item associated with the haptic pattern scheduler.
 */
static void haptics_pattern_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	uint8_t amplitude;
	uint16_t duration_ms;
	int err;

	if (!get_next_step(&amplitude, &duration_ms)) {
		err = drv2605_idle();
		history_haptic_end(DIAG_HAPTIC_OK, err);
		void (*completion)(void) = pattern_completion;
		pattern_completion = NULL;
		if (completion) {
			completion();
		}
		return;
	}

	err = drv2605_set_rtp(amplitude);
	if (err < 0) {
		(void)drv2605_idle();
		history_haptic_end(DIAG_HAPTIC_I2C_ERROR, err);
		void (*completion)(void) = pattern_completion;
		pattern_completion = NULL;
		if (completion) {
			completion();
		}
		return;
	}
	uint32_t started_ms = k_uptime_get_32();
	(void)k_work_reschedule(&haptics_pattern_work, K_MSEC(duration_ms));
	if (!history_haptic_active && amplitude != HAPTIC_RTP_OFF) {
		history_haptic_start((uint8_t)active_pattern, started_ms);
	}
}

static void haptics_effect_work_handler(struct k_work *work)
{
	uint8_t go;
	int err;

	ARG_UNUSED(work);
	/* Poll GO until the library effect finishes; bound the wait on faults. */
	err = drv2605_read_reg(DRV2605_REG_GO, &go);
	if (err < 0 || (go & 0x01) == 0 || ++effect_poll_count >= 1000) {
		int idle_err = drv2605_idle();
		history_haptic_end(err < 0 ? DIAG_HAPTIC_I2C_ERROR :
			(go & 0x01) ? DIAG_HAPTIC_TIMEOUT : DIAG_HAPTIC_OK,
			idle_err);
		return;
	}
	(void)k_work_reschedule(&haptics_effect_work, K_MSEC(10));
}

/**
 * PUBLIC API
 */

 static int nbm_bypass_init(void)
{
    uint8_t v;
    int err;

    k_msleep(25);

    err = i2c_write(haptic_i2c, (uint8_t[]){0x08, 0x00}, 2, 0x2E);
    if (err < 0) return err;

    err = i2c_reg_read_byte(haptic_i2c, 0x2E, 0x0A, &v);
    if (err < 0) return err;

    return i2c_reg_write_byte(haptic_i2c, 0x2E, 0x0A, v & ~0x10);
}

/**
 * @brief Initialize the haptic enable GPIO and the DRV2605 controller.
 * @return 0 on success, or a negative error code on failure.
 */
int haptics_init(void)
{
	int err;
	uint8_t status = 0;
	uint8_t reg;

	if (haptics_ready) {
		return 0;
	}

	if (!device_is_ready(haptic_i2c)) {
		return -ENODEV;
	}

	if (!gpio_is_ready_dt(&haptic_en)) {
		return -ENODEV;
	}

	err = gpio_pin_configure_dt(&haptic_en, GPIO_OUTPUT_ACTIVE);
	if (err < 0) {
		return err;
	}
	haptic_enabled = true;

	k_msleep(10);

	err = i2c_recover_bus(haptic_i2c);
	if (err < 0 && err != -ENOSYS) {
		goto fail;
	}

	drv2605_addr = DRV2605_I2C_ADDR_LOW;
	err = drv2605_probe_addr(drv2605_addr);

	if (err < 0) {
		drv2605_addr = DRV2605_I2C_ADDR_HIGH;
		err = drv2605_probe_addr(drv2605_addr);
	}

	if (err < 0) {
		err = -ENODEV;
		goto fail;
	}

	err = drv2605_read_reg(DRV2605_REG_STATUS, &status);
	if (err < 0) {
		goto fail;
	}

	err = drv2605_write_reg(DRV2605_REG_MODE, DRV2605_MODE_INTERNAL_TRIGGER);
	if (err < 0) {
		goto fail;
	}

	/* Select ERM actuator */
	err = drv2605_read_reg(DRV2605_REG_FEEDBACK_CONTROL, &reg);
	if (err < 0) {
		goto fail;
	}

	reg &= ~DRV2605_N_ERM_LRA;

	err = drv2605_write_reg(DRV2605_REG_FEEDBACK_CONTROL, reg);
	if (err < 0) {
		goto fail;
	}

	/* Select ERM open-loop and signed RTP, preserving other CONTROL3 bits. */
	err = drv2605_read_reg(DRV2605_REG_CONTROL3, &reg);
	if (err < 0) {
		goto fail;
	}
	reg = (reg | DRV2605_ERM_OPEN_LOOP) & ~DRV2605_DATA_FORMAT_RTP;
	err = drv2605_write_reg(DRV2605_REG_CONTROL3, reg);
	if (err < 0) {
		goto fail;
	}

	err = drv2605_write_reg(DRV2605_REG_OD_CLAMP,
                        DRV2605_OD_CLAMP_2V5);
	if (err < 0) {
		goto fail;
	}

	err = drv2605_idle();
	if (err < 0) {
		return err;
	}
	haptics_ready = true;
	return 0;

fail:
	(void)gpio_pin_set_dt(&haptic_en, 0);
	haptic_enabled = false;
	return err;
}

/**
 * @brief Cancel the active pattern and trigger one waveform library effect.
 * @param effect Effect to play.
 */
void haptics_play_effect(enum haptics_effect effect)
{
	if (atomic_get(&diagnostic_active)) {
		return;
	}
	haptics_test_indicator_request(atomic_get(&haptics_allowed));
	if (!haptics_ready || !atomic_get(&haptics_allowed) || pattern_completion) {
        return;
    }

	pattern_completion = NULL;
	(void)k_work_cancel_delayable_sync(&haptics_pattern_work, &pattern_work_sync);
	(void)k_work_cancel_delayable_sync(&haptics_effect_work, &effect_work_sync);
	history_haptic_end(DIAG_HAPTIC_INTERRUPTED, 0);
	int err = drv2605_wake();
	if (err < 0) {
		return;
	}

    active_pattern = HAPTICS_PATTERN_NONE;
    active_step_index = 0;

	err = drv2605_play_effect((uint8_t)effect);
    if (err < 0) {
		drv2605_idle();
		return;
    }
	uint32_t started_ms = k_uptime_get_32();
	effect_poll_count = 0;
	(void)k_work_schedule(&haptics_effect_work, K_MSEC(10));
	history_haptic_start(0x80u | (uint8_t)effect, started_ms);
}

/**
 * @brief Start a haptic pattern from its first step.
 * @param pattern Pattern to play, or HAPTICS_PATTERN_NONE to stop playback.
 */
int haptics_play_with_completion(enum haptics_pattern pattern,
				 void (*completion)(void))
{
	if (atomic_get(&diagnostic_active)) {
		return -EBUSY;
	}
	haptics_test_indicator_request(pattern != HAPTICS_PATTERN_NONE &&
					atomic_get(&haptics_allowed));
	if (!haptics_ready) {
		return -ENODEV;
    }
	if (!atomic_get(&haptics_allowed)) {
		return -EACCES;
	}
	if (pattern_completion && !completion) {
		return -EBUSY;
	}
	
	if (pattern == HAPTICS_PATTERN_NONE) {
		haptics_stop();
		return -EINVAL;
	}

	pattern_completion = NULL;
	(void)k_work_cancel_delayable_sync(&haptics_pattern_work, &pattern_work_sync);
	(void)k_work_cancel_delayable_sync(&haptics_effect_work, &effect_work_sync);
	history_haptic_end(DIAG_HAPTIC_INTERRUPTED, 0);
	int err = drv2605_wake();
	if (err < 0) {
		drv2605_idle();
		return err;
	}

	active_pattern = pattern;
	active_step_index = 0;
	pattern_completion = completion;

	if (k_work_schedule(&haptics_pattern_work, K_NO_WAIT) <= 0) {
		pattern_completion = NULL;
		(void)drv2605_idle();
		return -EIO;
	}
	return 0;
}

void haptics_play(enum haptics_pattern pattern)
{
	(void)haptics_play_with_completion(pattern, NULL);
}

/**
 * @brief Cancel the active pattern and place the DRV2605 in its idle state.
 */
void haptics_stop(void)
{
	haptics_diagnostic_cancel();
	pattern_completion = NULL;
	(void)k_work_cancel_delayable_sync(&haptics_pattern_work, &pattern_work_sync);
	(void)k_work_cancel_delayable_sync(&haptics_effect_work, &effect_work_sync);

	if (haptics_ready) {
		int err = drv2605_idle();
		history_haptic_end(DIAG_HAPTIC_INTERRUPTED, err);
	} else if (haptic_enabled) {
		/* Initialization may have failed after enabling the GPIO. */
		(void)gpio_pin_set_dt(&haptic_en, 0);
		haptic_enabled = false;
	}
}

void haptics_set_allowed(bool allowed)
{
	void (*completion)(void) = pattern_completion;
	atomic_set(&haptics_allowed, allowed);
	if (!allowed) {
		haptics_stop();
		if (completion) {
			completion();
		}
	}
}

/**
 * @brief Check whether the haptic controller was initialized successfully.
 * @return true if the controller is ready, otherwise false.
 */
bool haptics_is_ready(void)
{
	return haptics_ready;
}

int haptics_diagnostic_start(uint32_t session,
			     haptics_diagnostic_callback_t callback)
{
	if (session == 0 || callback == NULL) {
		return -EINVAL;
	}
	if (!atomic_cas(&diagnostic_active, 0, 1)) {
		return -EBUSY;
	}
	if (!atomic_get(&haptics_allowed) ||
	    active_pattern != HAPTICS_PATTERN_NONE || pattern_completion ||
	    k_work_delayable_is_pending(&haptics_pattern_work) ||
	    k_work_delayable_is_pending(&haptics_effect_work)) {
		atomic_clear(&diagnostic_active);
		return -EBUSY;
	}
	diagnostic_session = session;
	diagnostic_callback = callback;
	diagnostic_started = false;
	if (k_work_schedule(&haptics_diagnostic_work, K_NO_WAIT) <= 0) {
		atomic_clear(&diagnostic_active);
		return -EBUSY;
	}
	return 0;
}

void haptics_diagnostic_cancel(void)
{
	if (!atomic_get(&diagnostic_active)) {
		return;
	}
	atomic_clear(&diagnostic_active);
	(void)k_work_cancel_delayable_sync(&haptics_diagnostic_work,
					  &diagnostic_work_sync);
	(void)haptics_diagnostic_restore();
	diagnostic_started = false;
}

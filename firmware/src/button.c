#include "button.h"

#include <errno.h>
#include <stdbool.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/atomic.h>
#include "diag_history.h"

static const struct gpio_dt_spec button =
	GPIO_DT_SPEC_GET(DT_ALIAS(boton_emergencia), gpios);

static struct gpio_callback button_cb_data;

static struct k_work_delayable debounce_work;
static struct k_work_delayable click_window_work;
static struct k_work_delayable factory_hold_work;

static void debounce_work_handler(struct k_work *work);
static void click_window_work_handler(struct k_work *work);

static uint32_t press_start_ms;
static uint32_t diag_press_start_ms;
static uint32_t last_edge_ms;
static struct k_spinlock edge_lock;
static atomic_t pulse_count;

static bool last_stable_pressed = false;
static bool press_active = false;
static bool factory_threshold_sent;

static void send_button_event(event_type_t event)
{
	add_event(event);
}

static void factory_hold_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	int pressed = gpio_pin_get_dt(&button);
	if (pressed <= 0 || !press_active || factory_threshold_sent) {
		return;
	}
	uint32_t elapsed_ms = k_uptime_get_32() - press_start_ms;
	if (elapsed_ms < BUTTON_FACTORY_RESET_HOLD_MS) {
		(void)k_work_reschedule(&factory_hold_work,
				 K_MSEC(BUTTON_FACTORY_RESET_HOLD_MS - elapsed_ms));
		return;
	}

	factory_threshold_sent = true;
	(void)k_work_cancel_delayable(&click_window_work);
	atomic_set(&pulse_count, 0);
	send_button_event(EV_BTN_FACTORY_THRESHOLD);
}

void button_isr_handler(const struct device *dev,
			struct gpio_callback *cb,
			uint32_t pins)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);

	/* Keep the ISR work to one clock read and one protected word store. */
	uint32_t edge_ms = k_uptime_get_32();
	k_spinlock_key_t key = k_spin_lock(&edge_lock);
	last_edge_ms = edge_ms;
	k_spin_unlock(&edge_lock, key);
	(void)k_work_reschedule(&debounce_work, K_MSEC(DEBOUNTE_TIME_MS));
}

static void debounce_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	uint32_t now_ms = k_uptime_get_32();

	k_spinlock_key_t key = k_spin_lock(&edge_lock);
	uint32_t edge_ms = last_edge_ms;
	int pressed_raw = gpio_pin_get_dt(&button);
	k_spin_unlock(&edge_lock, key);
	if (pressed_raw < 0) {
		return;
	}

	bool pressed = pressed_raw != 0;

	if (pressed == last_stable_pressed) {
		return;
	}

	last_stable_pressed = pressed;

	if (pressed) {
		diag_press_start_ms = edge_ms;
		press_start_ms = now_ms;
		press_active = true;
		factory_threshold_sent = false;
		(void)k_work_reschedule(&factory_hold_work,
					 K_MSEC(BUTTON_FACTORY_RESET_HOLD_MS));

		if (atomic_get(&pulse_count) > 0) {
			(void)k_work_cancel_delayable(&click_window_work);
		}

		diag_record_at(DIAG_EV_BUTTON_PRESS, 0, 0, edge_ms);
		return;
	}

	if (!press_active) {
		return;
	}

	press_active = false;
	(void)k_work_cancel_delayable(&factory_hold_work);

	uint32_t press_time_ms = now_ms - press_start_ms;
	if (press_time_ms >= BUTTON_FACTORY_RESET_HOLD_MS || factory_threshold_sent) {
		(void)k_work_cancel_delayable(&click_window_work);
		atomic_set(&pulse_count, 0);
		if (!factory_threshold_sent) {
			send_button_event(EV_BTN_FACTORY_THRESHOLD);
		}
		send_button_event(EV_BTN_FACTORY_RESET);
		diag_record_at(DIAG_EV_BUTTON_RELEASE, 0,
			       edge_ms - diag_press_start_ms, edge_ms);
		return;
	}
	if (press_time_ms >= BUTTON_SUSPEND_HOLD_MS) {
		(void)k_work_cancel_delayable(&click_window_work);
		atomic_set(&pulse_count, 0);
		send_button_event(EV_BTN_SUSPEND_REQUEST);
		diag_record_at(DIAG_EV_BUTTON_RELEASE, 0,
			       edge_ms - diag_press_start_ms, edge_ms);
		return;
	}

	atomic_inc(&pulse_count);

	(void)k_work_reschedule(&click_window_work,
				 K_MSEC(CLICK_WINDOW_MS));
	diag_record_at(DIAG_EV_BUTTON_RELEASE, 0,
		       edge_ms - diag_press_start_ms, edge_ms);
}

static void click_window_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	uint32_t count = atomic_set(&pulse_count, 0);

	if (count == 0) {
		return;
	}

	if (count == 1) {
		send_button_event(EV_BTN_1_PULSE);
	} else if (count == 2) {
		send_button_event(EV_BTN_2_PULSE);
	} else {
		send_button_event(EV_BTN_EMERGENCY);
	}
}

int button_init(void)
{
	int ret;

	if (!gpio_is_ready_dt(&button)) {
		return -ENODEV;
	}

	ret = gpio_pin_configure_dt(&button, GPIO_INPUT);
	if (ret != 0) {
		return ret;
	}

	int initial_pressed = gpio_pin_get_dt(&button);
	if (initial_pressed < 0) {
		return initial_pressed;
	}

	last_stable_pressed = initial_pressed != 0;
	last_edge_ms = k_uptime_get_32();
	press_active = false;
	factory_threshold_sent = false;
	atomic_set(&pulse_count, 0);

	k_work_init_delayable(&debounce_work, debounce_work_handler);
	k_work_init_delayable(&click_window_work, click_window_work_handler);
	k_work_init_delayable(&factory_hold_work, factory_hold_work_handler);

	gpio_init_callback(&button_cb_data,
			   button_isr_handler,
			   BIT(button.pin));

	ret = gpio_add_callback(button.port, &button_cb_data);
	if (ret != 0) {
		return ret;
	}

	ret = gpio_pin_interrupt_configure_dt(&button, GPIO_INT_EDGE_BOTH);
	if (ret != 0) {
		(void)gpio_remove_callback(button.port, &button_cb_data);
		return ret;
	}

	return 0;
}

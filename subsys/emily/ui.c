/*
 * Copyright (c) 2026
 * SPDX-License-Identifier: Apache-2.0
 */

#include <emily/ui.h>

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/display.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#if defined(CONFIG_BUZZER)
#include <zephyr/drivers/buzzer.h>
#endif

#if defined(CONFIG_CHARACTER_FRAMEBUFFER)
#include <zephyr/display/cfb.h>
#endif

LOG_MODULE_REGISTER(emily_ui, CONFIG_EMILY_KIT_LOG_LEVEL);

#if DT_NODE_HAS_STATUS(DT_ALIAS(sw0), okay)
#define EMILY_HAS_BUTTON 1
static const struct gpio_dt_spec button = GPIO_DT_SPEC_GET(DT_ALIAS(sw0), gpios);
#else
#define EMILY_HAS_BUTTON 0
#endif

#if DT_HAS_CHOSEN(zephyr_display)
#define EMILY_HAS_DISPLAY 1
static const struct device *display = DEVICE_DT_GET(DT_CHOSEN(zephyr_display));
#else
#define EMILY_HAS_DISPLAY 0
#endif

#if defined(CONFIG_BUZZER) && DT_NODE_HAS_STATUS(DT_ALIAS(buzzer0), okay)
#define EMILY_HAS_BUZZER 1
static const struct device *buzzer = DEVICE_DT_GET(DT_ALIAS(buzzer0));
#else
#define EMILY_HAS_BUZZER 0
#endif

struct emily_ui_runtime {
	emily_button_event_handler_t handler;
	void *user_data;
	struct gpio_callback gpio_cb;
	struct k_work_delayable debounce_work;
	struct k_work_delayable short_work;
	bool last_pressed;
	bool pending_short;
	bool second_click_active;
	bool display_ready;
	int64_t press_start_ms;
	int64_t last_release_ms;
};

static struct emily_ui_runtime ui;

const char *emily_ui_status_name(enum emily_ui_status status)
{
	switch (status) {
	case EMILY_UI_READY:
		return "READY";
	case EMILY_UI_RECORDING:
		return "REC";
	case EMILY_UI_SAVED:
		return "SAVED";
	case EMILY_UI_PHOTO:
		return "PHOTO";
	case EMILY_UI_SYNCING:
		return "SYNCING";
	case EMILY_UI_SYNC_OK:
		return "SYNC OK";
	case EMILY_UI_ERROR:
		return "ERROR";
	default:
		return "UNKNOWN";
	}
}

const char *emily_button_event_name(enum emily_button_event_type type)
{
	switch (type) {
	case EMILY_BUTTON_SHORT_PRESS:
		return "short";
	case EMILY_BUTTON_LONG_PRESS:
		return "long";
	case EMILY_BUTTON_DOUBLE_CLICK:
		return "double";
	default:
		return "unknown";
	}
}

static void emit_button_event(enum emily_button_event_type type, int64_t uptime_ms)
{
	struct emily_button_event event = {
		.type = type,
		.uptime_ms = uptime_ms,
	};

	LOG_DBG("button event %s", emily_button_event_name(type));
	if (ui.handler != NULL) {
		ui.handler(&event, ui.user_data);
	}
}

static void short_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	if (ui.pending_short) {
		ui.pending_short = false;
		emit_button_event(EMILY_BUTTON_SHORT_PRESS,
				  ui.last_release_ms);
	}
}

static bool button_is_pressed(void)
{
#if EMILY_HAS_BUTTON
	int ret = gpio_pin_get_dt(&button);

	return ret > 0;
#else
	return false;
#endif
}

static void debounce_work_handler(struct k_work *work)
{
	bool pressed;
	int64_t now;

	ARG_UNUSED(work);

#if !EMILY_HAS_BUTTON
	return;
#endif

	pressed = button_is_pressed();
	if (pressed == ui.last_pressed) {
		return;
	}

	now = k_uptime_get();
	ui.last_pressed = pressed;

	if (pressed) {
		if (ui.pending_short &&
		    (now - ui.last_release_ms) <=
			    CONFIG_EMILY_UI_DOUBLE_CLICK_MS) {
			ui.second_click_active = true;
			(void)k_work_cancel_delayable(&ui.short_work);
		}
		ui.press_start_ms = now;
		return;
	}

	if ((now - ui.press_start_ms) >= CONFIG_EMILY_UI_LONG_PRESS_MS) {
		ui.pending_short = false;
		ui.second_click_active = false;
		(void)k_work_cancel_delayable(&ui.short_work);
		emit_button_event(EMILY_BUTTON_LONG_PRESS, now);
		return;
	}

	if (ui.second_click_active) {
		ui.pending_short = false;
		ui.second_click_active = false;
		(void)k_work_cancel_delayable(&ui.short_work);
		emit_button_event(EMILY_BUTTON_DOUBLE_CLICK, now);
		return;
	}

	ui.pending_short = true;
	ui.last_release_ms = now;
	(void)k_work_reschedule(&ui.short_work,
				 K_MSEC(CONFIG_EMILY_UI_DOUBLE_CLICK_MS));
}

static void button_isr(const struct device *dev, struct gpio_callback *cb,
		       uint32_t pins)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);

	(void)k_work_reschedule(&ui.debounce_work,
				 K_MSEC(CONFIG_EMILY_UI_DEBOUNCE_MS));
}

static int init_button(void)
{
#if EMILY_HAS_BUTTON
	int ret;

	if (!gpio_is_ready_dt(&button)) {
		return -ENODEV;
	}

	ret = gpio_pin_configure_dt(&button, GPIO_INPUT);
	if (ret < 0) {
		return ret;
	}

	ui.last_pressed = button_is_pressed();
	k_work_init_delayable(&ui.debounce_work, debounce_work_handler);
	k_work_init_delayable(&ui.short_work, short_work_handler);
	gpio_init_callback(&ui.gpio_cb, button_isr, BIT(button.pin));

	ret = gpio_add_callback(button.port, &ui.gpio_cb);
	if (ret < 0) {
		return ret;
	}

	return gpio_pin_interrupt_configure_dt(&button, GPIO_INT_EDGE_BOTH);
#else
	return -ENODEV;
#endif
}

static int init_display(void)
{
#if EMILY_HAS_DISPLAY && defined(CONFIG_CHARACTER_FRAMEBUFFER)
	int ret;

	if (!device_is_ready(display)) {
		return -ENODEV;
	}

	ret = display_blanking_off(display);
	if (ret < 0) {
		return ret;
	}

	ret = cfb_framebuffer_init(display);
	if (ret < 0) {
		return ret;
	}

	ui.display_ready = true;
	return 0;
#else
	return -ENODEV;
#endif
}

int emily_ui_init(emily_button_event_handler_t handler, void *user_data)
{
	int ret;

	memset(&ui, 0, sizeof(ui));
	ui.handler = handler;
	ui.user_data = user_data;

	ret = init_display();
	if (ret < 0) {
		LOG_WRN("display unavailable (%d)", ret);
	}

	ret = init_button();
	if (ret < 0) {
		LOG_WRN("button sw0 unavailable (%d)", ret);
	}

#if EMILY_HAS_BUZZER
	if (!device_is_ready(buzzer)) {
		LOG_WRN("buzzer0 alias exists but device is not ready");
	}
#else
	LOG_INF("buzzer0 alias is not present; audio feedback disabled");
#endif

	return 0;
}

int emily_ui_set_status(enum emily_ui_status status)
{
#if EMILY_HAS_DISPLAY && defined(CONFIG_CHARACTER_FRAMEBUFFER)
	int ret;

	if (!ui.display_ready) {
		return -ENODEV;
	}

	ret = cfb_framebuffer_clear(display, true);
	if (ret < 0) {
		return ret;
	}

	ret = cfb_print(display, emily_ui_status_name(status), 0, 0);
	if (ret < 0) {
		return ret;
	}

	return cfb_framebuffer_finalize(display);
#else
	ARG_UNUSED(status);
	return -ENODEV;
#endif
}

static int beep_once(uint32_t period_us, int32_t on_ms, int32_t off_ms)
{
#if EMILY_HAS_BUZZER
	int ret;

	if (!device_is_ready(buzzer)) {
		return -ENODEV;
	}

	ret = buzzer_beep(buzzer, period_us);
	if (ret < 0) {
		return ret;
	}

	k_sleep(K_MSEC(on_ms));
	(void)buzzer_stop(buzzer);
	if (off_ms > 0) {
		k_sleep(K_MSEC(off_ms));
	}

	return 0;
#else
	ARG_UNUSED(period_us);
	ARG_UNUSED(on_ms);
	ARG_UNUSED(off_ms);
	return -ENODEV;
#endif
}

int emily_ui_play_status(enum emily_ui_status status)
{
	switch (status) {
	case EMILY_UI_RECORDING:
		return beep_once(900, 90, 0);
	case EMILY_UI_SAVED:
		(void)beep_once(1200, 70, 60);
		return beep_once(1200, 70, 0);
	case EMILY_UI_PHOTO:
		return beep_once(650, 60, 0);
	case EMILY_UI_SYNC_OK:
		(void)beep_once(1500, 55, 40);
		return beep_once(1800, 55, 0);
	case EMILY_UI_ERROR:
		(void)beep_once(350, 140, 60);
		return beep_once(350, 140, 0);
	case EMILY_UI_SYNCING:
	case EMILY_UI_READY:
	default:
		return 0;
	}
}

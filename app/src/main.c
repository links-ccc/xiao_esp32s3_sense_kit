/*
 * Copyright (c) 2026
 * SPDX-License-Identifier: Apache-2.0
 */

#include "badge_app.h"

#include <emily/ui.h>

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/printk.h>

LOG_MODULE_REGISTER(badge_main, CONFIG_EMILY_KIT_LOG_LEVEL);

K_MSGQ_DEFINE(button_events, sizeof(struct emily_button_event), 8, 4);

static struct emily_storage storage;
static struct badge_store store;
static struct badge_capture capture;

static void button_handler(const struct emily_button_event *event,
			   void *user_data)
{
	struct k_msgq *queue = user_data;

	(void)k_msgq_put(queue, event, K_NO_WAIT);
}

static void show_event(const char *action, int ret,
		       const struct badge_event *event)
{
	if (ret < 0) {
		printk("%s failed ret=%d\n", action, ret);
		(void)emily_ui_set_status(EMILY_UI_ERROR);
		(void)emily_ui_play_status(EMILY_UI_ERROR);
		return;
	}

	if (event != NULL) {
		printk("%s ok event_id=%s bytes=%u\n", action, event->id,
		       event->bytes);
	} else {
		printk("%s ok\n", action);
	}

	(void)emily_ui_set_status(EMILY_UI_SAVED);
	(void)emily_ui_play_status(EMILY_UI_SAVED);
}

static void handle_button_event(const struct emily_button_event *event)
{
	struct badge_event created;
	struct badge_status status = {0};
	int ret;

	badge_capture_fill_status(&capture, &status);

	printk("button event: %s at %lld ms\n",
	       emily_button_event_name(event->type), event->uptime_ms);

	if (event->type == EMILY_BUTTON_LONG_PRESS) {
		if (status.state == BADGE_STATE_RECORDING) {
			ret = badge_record_stop(&capture, &created);
			show_event("record stop", ret, ret == 0 ? &created : NULL);
			(void)emily_ui_set_status(EMILY_UI_READY);
		} else {
			ret = badge_record_start(&capture);
			show_event("record start", ret, NULL);
			if (ret == 0 || ret == -EALREADY) {
				(void)emily_ui_set_status(EMILY_UI_RECORDING);
			}
		}
		return;
	}

	if (event->type == EMILY_BUTTON_DOUBLE_CLICK) {
		ret = badge_capture_photo(&capture, &created);
		show_event("photo", ret, ret == 0 ? &created : NULL);
		return;
	}

	printk("button event ignored\n");
}

int main(void)
{
	struct emily_button_event event;
	int ret;

	printk("\n=== Emily Badge %s ===\n", CONFIG_APP_FIRMWARE_VERSION);
	if (strlen(CONFIG_APP_STA_SSID) > 0U) {
		printk("Wi-Fi STA SSID=%s, fallback AP=%s, port=%d\n",
		       CONFIG_APP_STA_SSID, CONFIG_APP_SOFTAP_SSID,
		       CONFIG_APP_HTTP_PORT);
	} else {
		printk("SoftAP SSID=%s url=http://%s:%d/\n",
		       CONFIG_APP_SOFTAP_SSID, CONFIG_APP_SOFTAP_IP_ADDRESS,
		       CONFIG_APP_HTTP_PORT);
	}

	ret = emily_ui_init(button_handler, &button_events);
	printk("ui init ret=%d\n", ret);
	(void)emily_ui_set_status(EMILY_UI_READY);

	ret = emily_storage_mount(&storage);
	printk("storage mount ret=%d root=%s\n", ret, CONFIG_APP_STORAGE_ROOT);
	if (ret < 0) {
		(void)emily_ui_set_status(EMILY_UI_ERROR);
		return 0;
	}

	ret = badge_store_init(&store, &storage);
	printk("store init ret=%d\n", ret);
	if (ret < 0) {
		(void)emily_ui_set_status(EMILY_UI_ERROR);
		return 0;
	}

	ret = badge_wifi_start();
	printk("wifi start ret=%d\n", ret);
	if (ret < 0) {
		(void)emily_ui_set_status(EMILY_UI_ERROR);
	}

	ret = badge_capture_init(&capture, &store, &storage);
	printk("capture init ret=%d camera_ready=%d audio_ready=%d\n", ret,
	       capture.camera_ready, capture.audio_ready);

	ret = badge_http_server_start(&store, &capture);
	printk("http start ret=%d port=%d\n", ret, CONFIG_APP_HTTP_PORT);
	if (ret < 0) {
		(void)emily_ui_set_status(EMILY_UI_ERROR);
	}

	while (true) {
		if (k_msgq_get(&button_events, &event, K_FOREVER) == 0) {
			handle_button_event(&event);
		}
	}

	return 0;
}

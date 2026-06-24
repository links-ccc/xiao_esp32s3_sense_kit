/*
 * Copyright (c) 2026
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef EMILY_UI_H_
#define EMILY_UI_H_

#include <stdint.h>

enum emily_ui_status {
	EMILY_UI_READY,
	EMILY_UI_RECORDING,
	EMILY_UI_SAVED,
	EMILY_UI_PHOTO,
	EMILY_UI_SYNCING,
	EMILY_UI_SYNC_OK,
	EMILY_UI_ERROR,
};

enum emily_button_event_type {
	EMILY_BUTTON_SHORT_PRESS,
	EMILY_BUTTON_LONG_PRESS,
	EMILY_BUTTON_DOUBLE_CLICK,
};

struct emily_button_event {
	enum emily_button_event_type type;
	int64_t uptime_ms;
};

typedef void (*emily_button_event_handler_t)(
	const struct emily_button_event *event, void *user_data);

int emily_ui_init(emily_button_event_handler_t handler, void *user_data);
int emily_ui_set_status(enum emily_ui_status status);
int emily_ui_play_status(enum emily_ui_status status);

const char *emily_ui_status_name(enum emily_ui_status status);
const char *emily_button_event_name(enum emily_button_event_type type);

#endif /* EMILY_UI_H_ */

/*
 * Copyright (c) 2026
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef BADGE_APP_H_
#define BADGE_APP_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <emily/audio.h>
#include <emily/camera.h>
#include <emily/storage.h>

#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>

#define BADGE_EVENT_ID_MAX 24U
#define BADGE_EVENT_TYPE_MAX 8U
#define BADGE_CONTENT_TYPE_MAX 32U
#define BADGE_REMOTE_REF_MAX 96U

enum badge_runtime_state {
	BADGE_STATE_IDLE,
	BADGE_STATE_RECORDING,
	BADGE_STATE_BUSY,
	BADGE_STATE_ERROR,
};

struct badge_event {
	uint32_t seq;
	char id[BADGE_EVENT_ID_MAX];
	char type[BADGE_EVENT_TYPE_MAX];
	char path[EMILY_PATH_MAX];
	char content_type[BADGE_CONTENT_TYPE_MAX];
	uint32_t bytes;
	uint32_t duration_ms;
	uint32_t crc32;
	int64_t created_ms;
	bool uploaded;
	char remote_ref[BADGE_REMOTE_REF_MAX];
};

struct badge_store {
	struct emily_storage *storage;
	struct k_mutex lock;
	struct badge_event events[CONFIG_APP_MAX_EVENTS];
	uint32_t count;
	uint32_t next_seq;
	bool ready;
};

struct badge_capture {
	struct badge_store *store;
	struct emily_storage *storage;
	struct emily_audio_context audio;
	struct emily_camera_context camera;
	struct k_mutex lock;
	struct k_thread record_thread;
	struct fs_file_t wav_file;
	char wav_part[EMILY_PATH_MAX];
	char wav_final[EMILY_PATH_MAX];
	volatile bool stop_requested;
	bool recording;
	bool wav_open;
	bool camera_started;
	bool camera_ready;
	bool audio_ready;
	bool audio_real_ready;
	const char *audio_source_ready;
	uint32_t record_bytes;
	uint32_t record_crc;
	int64_t record_started_ms;
	int64_t last_sync_ms;
	int last_error;
};

struct badge_status {
	enum badge_runtime_state state;
	bool storage_ready;
	bool camera_ready;
	bool camera_probe_only;
	bool audio_ready;
	bool audio_real;
	bool wifi_sta_ready;
	bool wifi_ap_ready;
	uint32_t wifi_clients;
	uint32_t event_count;
	uint32_t pending_count;
	uint32_t uploaded_count;
	uint32_t free_heap;
	uint32_t free_psram;
	int wifi_rssi;
	int last_error;
	const char *ip_addr;
	const char *camera_format;
	const char *audio_source;
};

int badge_store_init(struct badge_store *store, struct emily_storage *storage);
int badge_store_append_event(struct badge_store *store, const char *type,
			     const char *path, const char *content_type,
			     uint32_t bytes, uint32_t duration_ms,
			     uint32_t crc32, struct badge_event *created);
int badge_store_ack(struct badge_store *store, const char *event_id,
		    const char *client_id, uint32_t bytes_received,
		    const char *remote_ref);
const struct badge_event *badge_store_find(struct badge_store *store,
					   const char *event_id);
uint32_t badge_store_count_status(struct badge_store *store, bool uploaded);
int badge_store_events_json(struct badge_store *store, const char *status,
			    uint32_t after_seq, char *buf, size_t buf_len);
int badge_store_events_v2_json(struct badge_store *store, const char *status,
			       uint32_t after_seq, char *buf, size_t buf_len);
int badge_store_status_json(struct badge_store *store,
			    const struct badge_status *status,
			    char *buf, size_t buf_len);
int badge_store_status_v2_json(struct badge_store *store,
			       const struct badge_status *status,
			       char *buf, size_t buf_len);

int badge_capture_init(struct badge_capture *cap, struct badge_store *store,
		       struct emily_storage *storage);
int badge_capture_photo(struct badge_capture *cap, struct badge_event *created);
int badge_record_start(struct badge_capture *cap);
int badge_record_stop(struct badge_capture *cap, struct badge_event *created);
void badge_capture_fill_status(struct badge_capture *cap,
			       struct badge_status *status);

int badge_wifi_start(void);
void badge_wifi_fill_status(struct badge_status *status);

int badge_http_server_start(struct badge_store *store, struct badge_capture *cap);

#endif /* BADGE_APP_H_ */

/*
 * Copyright (c) 2026
 * SPDX-License-Identifier: Apache-2.0
 */

#include "badge_app.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/logging/log.h>
#include <zephyr/sys/printk.h>

LOG_MODULE_REGISTER(badge_store, CONFIG_EMILY_KIT_LOG_LEVEL);

#define MANIFEST_PATH CONFIG_APP_STORAGE_ROOT "/manifest.jsonl"
#define ACK_PATH CONFIG_APP_STORAGE_ROOT "/ack.jsonl"
#define DEVICE_PATH CONFIG_APP_STORAGE_ROOT "/device.json"
#define AUDIO_DIR CONFIG_APP_STORAGE_ROOT "/audio"
#define PHOTO_DIR CONFIG_APP_STORAGE_ROOT "/photo"
#define TMP_DIR CONFIG_APP_STORAGE_ROOT "/tmp"
#define LOG_DIR CONFIG_APP_STORAGE_ROOT "/log"
#define LOAD_LINE_MAX 1024U

static int checked_snprintk(char *buf, size_t buf_len, const char *fmt, ...)
{
	va_list args;
	int len;

	va_start(args, fmt);
	len = vsnprintk(buf, buf_len, fmt, args);
	va_end(args);

	if (len < 0 || (size_t)len >= buf_len) {
		return -ENAMETOOLONG;
	}

	return len;
}

static int ensure_file(const char *path)
{
	struct fs_file_t file;
	int ret;

	fs_file_t_init(&file);
	ret = fs_open(&file, path, FS_O_CREATE | FS_O_READ | FS_O_APPEND);
	if (ret < 0) {
		return ret;
	}

	return fs_close(&file);
}

static int append_line(const char *path, const char *line, size_t len)
{
	struct fs_file_t file;
	int ret;

	fs_file_t_init(&file);
	ret = fs_open(&file, path, FS_O_CREATE | FS_O_WRITE | FS_O_APPEND);
	if (ret < 0) {
		return ret;
	}

	ret = emily_storage_write_all(&file, line, len);
	if (ret == 0) {
		ret = emily_storage_sync_file(&file);
	}

	fs_close(&file);
	return ret;
}

static int write_file(const char *path, const char *data, size_t len)
{
	struct fs_file_t file;
	int ret;

	fs_file_t_init(&file);
	ret = fs_open(&file, path, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret < 0) {
		return ret;
	}

	ret = emily_storage_write_all(&file, data, len);
	if (ret == 0) {
		ret = emily_storage_sync_file(&file);
	}

	fs_close(&file);
	return ret;
}

static const char *logical_path(const char *path)
{
	if (path != NULL && strncmp(path, "/SD:", 4) == 0) {
		return path + 4;
	}

	return path == NULL ? "" : path;
}

static const char *find_key(const char *line, const char *key)
{
	char needle[40];
	int ret = checked_snprintk(needle, sizeof(needle), "\"%s\":", key);

	if (ret < 0) {
		return NULL;
	}

	return strstr(line, needle);
}

static bool json_get_string(const char *line, const char *key, char *out,
			    size_t out_len)
{
	const char *p = find_key(line, key);
	size_t len = 0U;

	if (p == NULL || out == NULL || out_len == 0U) {
		return false;
	}

	p = strchr(p, '"');
	if (p == NULL) {
		return false;
	}
	p = strchr(p + 1, '"');
	if (p == NULL || p[1] != ':') {
		return false;
	}
	p = strchr(p + 2, '"');
	if (p == NULL) {
		return false;
	}
	p++;

	while (p[len] != '\0' && p[len] != '"' && len + 1U < out_len) {
		out[len] = p[len];
		len++;
	}

	out[len] = '\0';
	return p[len] == '"';
}

static bool json_get_u32(const char *line, const char *key, uint32_t *out)
{
	const char *p = find_key(line, key);
	unsigned long value;
	char *end = NULL;

	if (p == NULL || out == NULL) {
		return false;
	}

	p = strchr(p, ':');
	if (p == NULL) {
		return false;
	}

	value = strtoul(p + 1, &end, 10);
	if (end == p + 1) {
		return false;
	}

	*out = (uint32_t)value;
	return true;
}

static bool json_get_i64(const char *line, const char *key, int64_t *out)
{
	const char *p = find_key(line, key);
	long long value;
	char *end = NULL;

	if (p == NULL || out == NULL) {
		return false;
	}

	p = strchr(p, ':');
	if (p == NULL) {
		return false;
	}

	value = strtoll(p + 1, &end, 10);
	if (end == p + 1) {
		return false;
	}

	*out = value;
	return true;
}

static bool json_get_crc32(const char *line, uint32_t *out)
{
	char crc[16];
	char *end = NULL;
	unsigned long value;

	if (!json_get_string(line, "crc32", crc, sizeof(crc))) {
		return false;
	}

	value = strtoul(crc, &end, 16);
	if (end == crc) {
		return false;
	}

	*out = (uint32_t)value;
	return true;
}

static int store_insert_loaded(struct badge_store *store,
			       const struct badge_event *event)
{
	if (store->count >= ARRAY_SIZE(store->events)) {
		LOG_WRN("manifest load reached RAM event limit, dropping oldest");
		for (uint32_t i = 0U; i + 1U < store->count; i++) {
			store->events[i] = store->events[i + 1U];
		}
		store->count--;
	}

	store->events[store->count++] = *event;
	if (event->seq >= store->next_seq) {
		store->next_seq = event->seq + 1U;
	}

	return 0;
}

static bool store_drop_at(struct badge_store *store, uint32_t index)
{
	if (store == NULL || index >= store->count) {
		return false;
	}

	for (uint32_t i = index; i + 1U < store->count; i++) {
		store->events[i] = store->events[i + 1U];
	}
	store->count--;
	return true;
}

static bool store_drop_oldest_uploaded(struct badge_store *store)
{
	if (store == NULL) {
		return false;
	}

	for (uint32_t i = 0U; i < store->count; i++) {
		if (store->events[i].uploaded) {
			LOG_INF("dropping uploaded event %s from RAM", store->events[i].id);
			return store_drop_at(store, i);
		}
	}

	return false;
}

static bool json_get_string_fallback(const char *line, const char *primary,
				     const char *fallback, char *out,
				     size_t out_len)
{
	if (json_get_string(line, primary, out, out_len)) {
		return true;
	}

	return json_get_string(line, fallback, out, out_len);
}

static bool json_get_u32_fallback(const char *line, const char *primary,
				  const char *fallback, uint32_t *out)
{
	if (json_get_u32(line, primary, out)) {
		return true;
	}

	return json_get_u32(line, fallback, out);
}

static int parse_manifest_line(struct badge_store *store, const char *line)
{
	struct badge_event event = {0};

	if (!json_get_u32(line, "seq", &event.seq) ||
	    !json_get_string(line, "event_id", event.id, sizeof(event.id)) ||
	    !json_get_string(line, "type", event.type, sizeof(event.type)) ||
	    !json_get_string_fallback(line, "path", "file_path", event.path,
				      sizeof(event.path)) ||
	    !json_get_string_fallback(line, "content_type", "mime",
				      event.content_type,
				      sizeof(event.content_type)) ||
	    !json_get_u32_fallback(line, "bytes", "size_bytes",
				   &event.bytes)) {
		return -EINVAL;
	}

	if (strncmp(event.path, CONFIG_APP_STORAGE_ROOT,
		    strlen(CONFIG_APP_STORAGE_ROOT)) != 0 &&
	    strncmp(event.path, "/badge/", 7) == 0 &&
	    strncmp(CONFIG_APP_STORAGE_ROOT, "/SD:", 4) == 0) {
		char actual[EMILY_PATH_MAX];
		int len = checked_snprintk(actual, sizeof(actual), "/SD:%s",
					   event.path);

		if (len < 0) {
			return len;
		}
		strncpy(event.path, actual, sizeof(event.path));
		event.path[sizeof(event.path) - 1U] = '\0';
	}

	(void)json_get_u32(line, "duration_ms", &event.duration_ms);
	(void)json_get_crc32(line, &event.crc32);
	(void)json_get_i64(line, "created_ms", &event.created_ms);
	return store_insert_loaded(store, &event);
}

static void apply_ack_line(struct badge_store *store, const char *line)
{
	char id[BADGE_EVENT_ID_MAX];
	char remote_ref[BADGE_REMOTE_REF_MAX];
	uint32_t bytes = 0U;

	if (!json_get_string(line, "event_id", id, sizeof(id)) ||
	    !json_get_u32(line, "bytes_received", &bytes)) {
		return;
	}

	(void)json_get_string(line, "remote_ref", remote_ref, sizeof(remote_ref));

	for (uint32_t i = 0U; i < store->count; i++) {
		if (strcmp(store->events[i].id, id) == 0 &&
		    store->events[i].bytes == bytes) {
			store->events[i].uploaded = true;
			strncpy(store->events[i].remote_ref, remote_ref,
				sizeof(store->events[i].remote_ref));
			store->events[i].remote_ref[sizeof(store->events[i].remote_ref) - 1U] = '\0';
			return;
		}
	}
}

static int load_lines(const char *path,
		      int (*line_cb)(struct badge_store *store, const char *line),
		      struct badge_store *store)
{
	struct fs_file_t file;
	char line[LOAD_LINE_MAX];
	size_t used = 0U;
	uint8_t ch;
	int ret;

	fs_file_t_init(&file);
	ret = fs_open(&file, path, FS_O_READ);
	if (ret < 0) {
		return ret == -ENOENT ? 0 : ret;
	}

	while (fs_read(&file, &ch, 1) == 1) {
		if (ch == '\r') {
			continue;
		}
		if (ch == '\n') {
			line[used] = '\0';
			if (used > 0U) {
				(void)line_cb(store, line);
			}
			used = 0U;
			continue;
		}
		if (used + 1U < sizeof(line)) {
			line[used++] = (char)ch;
		}
	}

	if (used > 0U) {
		line[used] = '\0';
		(void)line_cb(store, line);
	}

	return fs_close(&file);
}

static int ack_line_cb(struct badge_store *store, const char *line)
{
	apply_ack_line(store, line);
	return 0;
}

static int write_device_descriptor(void)
{
	char json[512];
	int len;

	len = checked_snprintk(
		json, sizeof(json),
		"{\"schema\":\"badge.device.v1\","
		"\"device_id\":\"%s\","
		"\"device_name\":\"%s\","
		"\"firmware\":\"%s\","
		"\"hardware\":\"%s\","
		"\"storage_root\":\"%s\","
		"\"capabilities\":{\"audio_recording\":true,"
		"\"photo_capture\":true,\"sd_storage\":true,"
		"\"http_file_streaming\":true,\"ack_status\":true},"
		"\"api\":{\"version\":\"v1\",\"base_path\":\"/api/v1\"}}\n",
		CONFIG_APP_DEVICE_ID, CONFIG_APP_BADGE_NAME,
		CONFIG_APP_FIRMWARE_VERSION, CONFIG_APP_HARDWARE_NAME,
		logical_path(CONFIG_APP_STORAGE_ROOT));
	if (len < 0) {
		return len;
	}

	return write_file(DEVICE_PATH, json, (size_t)len);
}

int badge_store_init(struct badge_store *store, struct emily_storage *storage)
{
	int ret;

	if (store == NULL || storage == NULL) {
		return -EINVAL;
	}

	memset(store, 0, sizeof(*store));
	store->storage = storage;
	store->next_seq = 1U;
	k_mutex_init(&store->lock);

	ret = emily_storage_ensure_dir(CONFIG_APP_STORAGE_ROOT);
	if (ret < 0) {
		return ret;
	}
	ret = emily_storage_ensure_dir(AUDIO_DIR);
	if (ret < 0) {
		return ret;
	}
	ret = emily_storage_ensure_dir(PHOTO_DIR);
	if (ret < 0) {
		return ret;
	}
	ret = emily_storage_ensure_dir(TMP_DIR);
	if (ret < 0) {
		return ret;
	}
	ret = emily_storage_ensure_dir(LOG_DIR);
	if (ret < 0) {
		return ret;
	}
	ret = ensure_file(MANIFEST_PATH);
	if (ret < 0) {
		return ret;
	}
	ret = ensure_file(ACK_PATH);
	if (ret < 0) {
		return ret;
	}
	ret = write_device_descriptor();
	if (ret < 0) {
		return ret;
	}

	k_mutex_lock(&store->lock, K_FOREVER);
	ret = load_lines(MANIFEST_PATH, parse_manifest_line, store);
	if (ret == 0) {
		ret = load_lines(ACK_PATH, ack_line_cb, store);
	}
	store->ready = ret == 0;
	k_mutex_unlock(&store->lock);

	LOG_INF("store ready=%d events=%u next_seq=%u", store->ready,
		store->count, store->next_seq);
	return ret;
}

int badge_store_append_event(struct badge_store *store, const char *type,
			     const char *path, const char *content_type,
			     uint32_t bytes, uint32_t duration_ms,
			     uint32_t crc32, struct badge_event *created)
{
	struct badge_event event = {0};
	char line[LOAD_LINE_MAX];
	int len;
	int ret;

	if (store == NULL || type == NULL || path == NULL ||
	    content_type == NULL) {
		return -EINVAL;
	}

	k_mutex_lock(&store->lock, K_FOREVER);
	if (store->count >= ARRAY_SIZE(store->events)) {
		if (!store_drop_oldest_uploaded(store)) {
			k_mutex_unlock(&store->lock);
			return -ENOSPC;
		}
	}

	event.seq = store->next_seq++;
	(void)checked_snprintk(event.id, sizeof(event.id), "e%06u", event.seq);
	strncpy(event.type, type, sizeof(event.type));
	event.type[sizeof(event.type) - 1U] = '\0';
	strncpy(event.path, path, sizeof(event.path));
	event.path[sizeof(event.path) - 1U] = '\0';
	strncpy(event.content_type, content_type, sizeof(event.content_type));
	event.content_type[sizeof(event.content_type) - 1U] = '\0';
	event.bytes = bytes;
	event.duration_ms = duration_ms;
	event.crc32 = crc32;
	event.created_ms = k_uptime_get();

	if (strcmp(event.type, "audio") == 0) {
		len = checked_snprintk(
			line, sizeof(line),
			"{\"schema\":\"badge.event.v1\","
			"\"seq\":%u,\"event_id\":\"%s\",\"type\":\"%s\","
			"\"status\":\"ready\",\"created_ms\":%lld,"
			"\"path\":\"%s\",\"file_path\":\"%s\","
			"\"content_type\":\"%s\",\"mime\":\"%s\","
			"\"bytes\":%u,\"size_bytes\":%u,"
			"\"duration_ms\":%u,\"crc32\":\"%08x\","
			"\"sample_rate\":%u,\"bits_per_sample\":%u,"
			"\"channels\":%u}\n",
			event.seq, event.id, event.type, event.created_ms,
			event.path, logical_path(event.path), event.content_type,
			event.content_type, event.bytes, event.bytes,
			event.duration_ms, event.crc32, EMILY_AUDIO_RATE_HZ,
			EMILY_AUDIO_BITS, EMILY_AUDIO_CHANNELS);
	} else {
		len = checked_snprintk(
			line, sizeof(line),
			"{\"schema\":\"badge.event.v1\","
			"\"seq\":%u,\"event_id\":\"%s\",\"type\":\"%s\","
			"\"status\":\"ready\",\"created_ms\":%lld,"
			"\"path\":\"%s\",\"file_path\":\"%s\","
			"\"content_type\":\"%s\",\"mime\":\"%s\","
			"\"bytes\":%u,\"size_bytes\":%u,"
			"\"duration_ms\":%u,\"crc32\":\"%08x\","
			"\"width\":%u,\"height\":%u}\n",
			event.seq, event.id, event.type, event.created_ms,
			event.path, logical_path(event.path), event.content_type,
			event.content_type, event.bytes, event.bytes,
			event.duration_ms, event.crc32, CONFIG_EMILY_CAMERA_WIDTH,
			CONFIG_EMILY_CAMERA_HEIGHT);
	}
	if (len < 0) {
		k_mutex_unlock(&store->lock);
		return len;
	}

	ret = append_line(MANIFEST_PATH, line, (size_t)len);
	if (ret == 0) {
		store->events[store->count++] = event;
		if (created != NULL) {
			*created = event;
		}
	}

	k_mutex_unlock(&store->lock);
	return ret;
}

int badge_store_ack(struct badge_store *store, const char *event_id,
		    const char *client_id, uint32_t bytes_received,
		    const char *remote_ref)
{
	char line[LOAD_LINE_MAX];
	int len;
	int ret = -ENOENT;

	if (store == NULL || event_id == NULL || client_id == NULL) {
		return -EINVAL;
	}

	k_mutex_lock(&store->lock, K_FOREVER);
	for (uint32_t i = 0U; i < store->count; i++) {
		struct badge_event *event = &store->events[i];

		if (strcmp(event->id, event_id) != 0) {
			continue;
		}
		if (event->bytes != bytes_received) {
			ret = -EMSGSIZE;
			break;
		}
		if (event->uploaded) {
			ret = 0;
			break;
		}

		len = checked_snprintk(
			line, sizeof(line),
			"{\"schema\":\"badge.ack.v1\","
			"\"event_id\":\"%s\",\"client_id\":\"%s\","
			"\"status\":\"uploaded\",\"bytes_received\":%u,"
			"\"remote_ref\":\"%s\",\"ack_ms\":%lld,"
			"\"acked_ms\":%lld}\n",
			event_id, client_id, bytes_received,
			remote_ref == NULL ? "" : remote_ref, k_uptime_get(),
			k_uptime_get());
		if (len < 0) {
			ret = len;
			break;
		}

		ret = append_line(ACK_PATH, line, (size_t)len);
		if (ret == 0) {
			event->uploaded = true;
			strncpy(event->remote_ref, remote_ref == NULL ? "" : remote_ref,
				sizeof(event->remote_ref));
			event->remote_ref[sizeof(event->remote_ref) - 1U] = '\0';
		}
		break;
	}
	k_mutex_unlock(&store->lock);

	return ret;
}

const struct badge_event *badge_store_find(struct badge_store *store,
					   const char *event_id)
{
	if (store == NULL || event_id == NULL) {
		return NULL;
	}

	for (uint32_t i = 0U; i < store->count; i++) {
		if (strcmp(store->events[i].id, event_id) == 0) {
			return &store->events[i];
		}
	}

	return NULL;
}

uint32_t badge_store_count_status(struct badge_store *store, bool uploaded)
{
	uint32_t count = 0U;

	if (store == NULL) {
		return 0U;
	}

	k_mutex_lock(&store->lock, K_FOREVER);
	for (uint32_t i = 0U; i < store->count; i++) {
		if (store->events[i].uploaded == uploaded) {
			count++;
		}
	}
	k_mutex_unlock(&store->lock);

	return count;
}

static bool status_matches(const struct badge_event *event, const char *status)
{
	if (status == NULL || status[0] == '\0' || strcmp(status, "all") == 0) {
		return true;
	}
	if (strcmp(status, "pending") == 0) {
		return !event->uploaded;
	}
	if (strcmp(status, "uploaded") == 0) {
		return event->uploaded;
	}

	return false;
}

int badge_store_events_json(struct badge_store *store, const char *status,
			    uint32_t after_seq, char *buf, size_t buf_len)
{
	size_t off = 0U;
	int ret;

	if (store == NULL || buf == NULL || buf_len == 0U) {
		return -EINVAL;
	}

	k_mutex_lock(&store->lock, K_FOREVER);
	ret = checked_snprintk(buf, buf_len, "{\"events\":[");
	if (ret < 0) {
		goto out;
	}
	off = (size_t)ret;

	for (uint32_t i = 0U, emitted = 0U; i < store->count; i++) {
		const struct badge_event *event = &store->events[i];
		const char *state = event->uploaded ? "uploaded" : "pending";

		if (event->seq <= after_seq || !status_matches(event, status)) {
			continue;
		}

		ret = checked_snprintk(
			&buf[off], buf_len - off,
			"%s{\"seq\":%u,\"event_id\":\"%s\",\"type\":\"%s\","
			"\"status\":\"%s\",\"bytes\":%u,\"duration_ms\":%u,"
			"\"crc32\":\"%08x\",\"content_type\":\"%s\"}",
			emitted++ == 0U ? "" : ",", event->seq, event->id,
			event->type, state, event->bytes, event->duration_ms,
			event->crc32, event->content_type);
		if (ret < 0) {
			goto out;
		}
		off += (size_t)ret;
	}

	ret = checked_snprintk(&buf[off], buf_len - off,
			       "],\"count\":%u,\"next_seq\":%u}\n",
			       store->count, store->next_seq);
out:
	k_mutex_unlock(&store->lock);
	return ret < 0 ? ret : 0;
}

int badge_store_events_v2_json(struct badge_store *store, const char *status,
			       uint32_t after_seq, char *buf, size_t buf_len)
{
	size_t off = 0U;
	uint32_t emitted = 0U;
	int ret;

	if (store == NULL || buf == NULL || buf_len == 0U) {
		return -EINVAL;
	}

	k_mutex_lock(&store->lock, K_FOREVER);
	ret = checked_snprintk(
		buf, buf_len,
		"{\"schema\":\"badge.events.v1\",\"device_id\":\"%s\","
		"\"events\":[",
		CONFIG_APP_DEVICE_ID);
	if (ret < 0) {
		goto out;
	}
	off = (size_t)ret;

	for (uint32_t i = 0U; i < store->count; i++) {
		const struct badge_event *event = &store->events[i];
		const char *state = event->uploaded ? "uploaded" : "pending";

		if (event->seq <= after_seq || !status_matches(event, status)) {
			continue;
		}

		ret = checked_snprintk(
			&buf[off], buf_len - off,
			"%s{\"seq\":%u,\"event_id\":\"%s\",\"type\":\"%s\","
			"\"status\":\"%s\",\"created_ms\":%lld,"
			"\"file_path\":\"%s\",\"mime\":\"%s\","
			"\"size_bytes\":%u,\"duration_ms\":%u,"
			"\"file_url\":\"/api/v1/file?event_id=%s\"}",
			emitted == 0U ? "" : ",", event->seq, event->id,
			event->type, state, event->created_ms,
			logical_path(event->path), event->content_type,
			event->bytes, event->duration_ms, event->id);
		if (ret < 0) {
			goto out;
		}
		off += (size_t)ret;
		emitted++;
	}

	ret = checked_snprintk(&buf[off], buf_len - off,
			       "],\"count\":%u,\"next_seq\":%u}\n",
			       emitted, store->next_seq);
out:
	k_mutex_unlock(&store->lock);
	return ret < 0 ? ret : 0;
}

int badge_store_status_json(struct badge_store *store,
			    const struct badge_status *status,
			    char *buf, size_t buf_len)
{
	if (store == NULL || status == NULL || buf == NULL) {
		return -EINVAL;
	}

	return checked_snprintk(
		buf, buf_len,
		"{\"firmware\":\"%s\",\"device\":\"%s\",\"state\":\"%s\","
		"\"ip\":\"%s\",\"storage_ready\":%s,\"camera_ready\":%s,"
		"\"camera_probe_only\":%s,\"camera_format\":\"%s\","
		"\"audio_ready\":%s,\"audio_real\":%s,\"audio_source\":\"%s\","
		"\"wifi_sta_ready\":%s,\"wifi_ap_ready\":%s,\"wifi_clients\":%u,"
		"\"events\":%u,\"pending\":%u,\"uploaded\":%u,"
		"\"last_error\":%d}\n",
		CONFIG_APP_FIRMWARE_VERSION, CONFIG_APP_BADGE_NAME,
		status->state == BADGE_STATE_RECORDING ? "recording" :
		status->state == BADGE_STATE_BUSY ? "busy" :
		status->state == BADGE_STATE_ERROR ? "error" : "idle",
		status->ip_addr == NULL ? "" : status->ip_addr,
		status->storage_ready ? "true" : "false",
		status->camera_ready ? "true" : "false",
		status->camera_probe_only ? "true" : "false",
		status->camera_format == NULL ? "" : status->camera_format,
		status->audio_ready ? "true" : "false",
		status->audio_real ? "true" : "false",
		status->audio_source == NULL ? "" : status->audio_source,
		status->wifi_sta_ready ? "true" : "false",
		status->wifi_ap_ready ? "true" : "false", status->wifi_clients,
		status->event_count, status->pending_count, status->uploaded_count,
		status->last_error) < 0 ? -ENAMETOOLONG : 0;
}

int badge_store_status_v2_json(struct badge_store *store,
			       const struct badge_status *status,
			       char *buf, size_t buf_len)
{
	const char *state;

	if (store == NULL || status == NULL || buf == NULL) {
		return -EINVAL;
	}

	state = status->state == BADGE_STATE_RECORDING ? "recording" :
		status->state == BADGE_STATE_BUSY ? "busy" :
		status->state == BADGE_STATE_ERROR ? "error" : "idle";

	return checked_snprintk(
		buf, buf_len,
		"{\"schema\":\"badge.status.v1\","
		"\"device_id\":\"%s\",\"device_name\":\"%s\","
		"\"firmware\":\"%s\",\"hardware\":\"%s\","
		"\"state\":\"%s\",\"sd_ready\":%s,"
		"\"camera_ready\":%s,\"camera_probe_only\":%s,"
		"\"camera_format\":\"%s\",\"mic_ready\":%s,"
		"\"mic_real\":%s,\"audio_source\":\"%s\","
		"\"ip\":\"%s\",\"wifi_sta_ready\":%s,\"wifi_ap_ready\":%s,"
		"\"wifi_clients\":%u,\"wifi_rssi\":%d,"
		"\"free_heap\":%u,\"free_psram\":%u,"
		"\"events\":%u,\"pending\":%u,\"uploaded\":%u,"
		"\"last_error\":%d}\n",
		CONFIG_APP_DEVICE_ID, CONFIG_APP_BADGE_NAME,
		CONFIG_APP_FIRMWARE_VERSION, CONFIG_APP_HARDWARE_NAME,
		state, status->storage_ready ? "true" : "false",
		status->camera_ready ? "true" : "false",
		status->camera_probe_only ? "true" : "false",
		status->camera_format == NULL ? "" : status->camera_format,
		status->audio_ready ? "true" : "false",
		status->audio_real ? "true" : "false",
		status->audio_source == NULL ? "" : status->audio_source,
		status->ip_addr == NULL ? "" : status->ip_addr,
		status->wifi_sta_ready ? "true" : "false",
		status->wifi_ap_ready ? "true" : "false",
		status->wifi_clients, status->wifi_rssi, status->free_heap,
		status->free_psram, status->event_count, status->pending_count,
		status->uploaded_count, status->last_error) < 0 ? -ENAMETOOLONG :
								 0;
}

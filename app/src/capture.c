/*
 * Copyright (c) 2026
 * SPDX-License-Identifier: Apache-2.0
 */

#include "badge_app.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

LOG_MODULE_REGISTER(badge_capture, CONFIG_EMILY_KIT_LOG_LEVEL);

K_THREAD_STACK_DEFINE(record_stack, CONFIG_APP_RECORD_STACK_SIZE);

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

static const char *photo_extension(void)
{
	return IS_ENABLED(CONFIG_EMILY_CAMERA_JPEG) ? "jpg" : "raw";
}

static const char *photo_content_type(void)
{
	return IS_ENABLED(CONFIG_EMILY_CAMERA_JPEG) ? "image/jpeg" :
						      "application/octet-stream";
}

static int make_unique_path(char *path, size_t path_len, const char *dir,
			    const char *prefix, const char *ext)
{
	return checked_snprintk(path, path_len, "%s/%s_%lld.%s", dir, prefix,
			       k_uptime_get(), ext);
}

static void record_thread_entry(void *p1, void *p2, void *p3)
{
	struct badge_capture *cap = p1;
	int16_t samples[CONFIG_APP_RECORD_CHUNK_SAMPLES];
	const int64_t max_ms = CONFIG_APP_RECORD_MAX_SECONDS > 0 ?
				       (int64_t)CONFIG_APP_RECORD_MAX_SECONDS * 1000LL :
				       0LL;

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	while (!cap->stop_requested) {
		size_t got = 0U;
		size_t bytes;
		int ret;
		int64_t now;

		if (max_ms > 0LL &&
		    (k_uptime_get() - cap->record_started_ms) >= max_ms) {
			cap->stop_requested = true;
			break;
		}

		ret = emily_audio_read(&cap->audio, samples, ARRAY_SIZE(samples),
				       &got);
		if (ret < 0) {
			cap->last_error = ret;
			cap->stop_requested = true;
			break;
		}

		bytes = got * sizeof(samples[0]);
		ret = emily_storage_write_all(&cap->wav_file, samples, bytes);
		if (ret < 0) {
			cap->last_error = ret;
			cap->stop_requested = true;
			break;
		}

		cap->record_crc = emily_crc32_update(cap->record_crc, samples,
						     bytes);
		cap->record_bytes += (uint32_t)bytes;

		now = k_uptime_get();
		if ((now - cap->last_sync_ms) >=
		    ((int64_t)CONFIG_APP_RECORD_SYNC_SECONDS * 1000LL)) {
			(void)emily_storage_sync_file(&cap->wav_file);
			cap->last_sync_ms = now;
		}
	}
}

int badge_capture_init(struct badge_capture *cap, struct badge_store *store,
		       struct emily_storage *storage)
{
	int ret;

	if (cap == NULL || store == NULL || storage == NULL) {
		return -EINVAL;
	}

	memset(cap, 0, sizeof(*cap));
	cap->store = store;
	cap->storage = storage;
	k_mutex_init(&cap->lock);

	ret = emily_camera_start(&cap->camera);
	cap->camera_started = ret == 0;
	cap->camera_ready = ret == 0 && cap->camera.streaming;
	if (ret < 0) {
		cap->last_error = ret;
		LOG_WRN("camera unavailable (%d)", ret);
	} else {
		LOG_INF("camera init format=%s streaming=%d sensor=%d",
			emily_camera_format_name(&cap->camera),
			cap->camera.streaming, cap->camera.sensor_ready);
	}

	ret = emily_audio_start(&cap->audio, EMILY_AUDIO_RATE_HZ);
	if (ret == 0) {
		cap->audio_ready = true;
		cap->audio_real_ready = emily_audio_using_real_input(&cap->audio);
		cap->audio_source_ready = emily_audio_source_name(&cap->audio);
		(void)emily_audio_stop(&cap->audio);
	} else {
		cap->last_error = ret;
		LOG_WRN("audio init failed (%d)", ret);
	}

	return 0;
}

int badge_capture_photo(struct badge_capture *cap, struct badge_event *created)
{
	char final_path[EMILY_PATH_MAX];
	char part_path[EMILY_PATH_MAX];
	uint32_t bytes = 0U;
	int ret;

	if (cap == NULL) {
		return -EINVAL;
	}

	k_mutex_lock(&cap->lock, K_FOREVER);
	if (cap->recording) {
		k_mutex_unlock(&cap->lock);
		return -EBUSY;
	}
	if (!cap->camera_ready) {
		ret = cap->camera.sensor_ready ? -ENOTSUP : -ENODEV;
		k_mutex_unlock(&cap->lock);
		return ret;
	}

	ret = make_unique_path(final_path, sizeof(final_path),
			       CONFIG_APP_STORAGE_ROOT "/photo", "photo",
			       photo_extension());
	if (ret < 0) {
		goto out;
	}

	ret = emily_storage_part_path(final_path, part_path, sizeof(part_path));
	if (ret < 0) {
		goto out;
	}

	ret = emily_camera_capture_to_file(&cap->camera, part_path, NULL, &bytes);
	if (ret < 0) {
		cap->last_error = ret;
		goto out;
	}

	ret = emily_storage_promote_part(part_path, final_path);
	if (ret < 0) {
		cap->last_error = ret;
		goto out;
	}

	ret = badge_store_append_event(cap->store, "photo", final_path,
				       photo_content_type(), bytes, 0U, 0U,
				       created);
	if (ret < 0) {
		cap->last_error = ret;
	} else {
		cap->last_error = 0;
	}

out:
	k_mutex_unlock(&cap->lock);
	return ret;
}

int badge_record_start(struct badge_capture *cap)
{
	int ret;

	if (cap == NULL) {
		return -EINVAL;
	}

	k_mutex_lock(&cap->lock, K_FOREVER);
	if (cap->recording) {
		k_mutex_unlock(&cap->lock);
		return -EALREADY;
	}

	ret = make_unique_path(cap->wav_final, sizeof(cap->wav_final),
			       CONFIG_APP_STORAGE_ROOT "/audio", "audio", "wav");
	if (ret < 0) {
		goto fail_locked;
	}

	ret = emily_storage_part_path(cap->wav_final, cap->wav_part,
				      sizeof(cap->wav_part));
	if (ret < 0) {
		goto fail_locked;
	}

	ret = emily_audio_start(&cap->audio, EMILY_AUDIO_RATE_HZ);
	if (ret < 0) {
		goto fail_locked;
	}
	cap->audio_ready = true;
	cap->audio_real_ready = emily_audio_using_real_input(&cap->audio);
	cap->audio_source_ready = emily_audio_source_name(&cap->audio);

	fs_file_t_init(&cap->wav_file);
	ret = fs_open(&cap->wav_file, cap->wav_part,
		      FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret < 0) {
		(void)emily_audio_stop(&cap->audio);
		goto fail_locked;
	}
	cap->wav_open = true;

	ret = emily_wav_begin(&cap->wav_file, EMILY_AUDIO_RATE_HZ,
			      EMILY_AUDIO_CHANNELS, EMILY_AUDIO_BITS);
	if (ret < 0) {
		fs_close(&cap->wav_file);
		cap->wav_open = false;
		(void)emily_audio_stop(&cap->audio);
		goto fail_locked;
	}

	cap->record_bytes = 0U;
	cap->record_crc = 0U;
	cap->record_started_ms = k_uptime_get();
	cap->last_sync_ms = cap->record_started_ms;
	cap->stop_requested = false;
	cap->last_error = 0;
	cap->recording = true;

	k_thread_create(&cap->record_thread, record_stack,
			K_THREAD_STACK_SIZEOF(record_stack), record_thread_entry,
			cap, NULL, NULL, 7, 0, K_NO_WAIT);
	k_thread_name_set(&cap->record_thread, "badge_record");
	k_mutex_unlock(&cap->lock);

	LOG_INF("recording started path=%s", cap->wav_part);
	return 0;

fail_locked:
	cap->last_error = ret;
	k_mutex_unlock(&cap->lock);
	return ret;
}

int badge_record_stop(struct badge_capture *cap, struct badge_event *created)
{
	uint32_t duration_ms;
	uint32_t bytes;
	uint32_t crc;
	int ret;

	if (cap == NULL) {
		return -EINVAL;
	}

	k_mutex_lock(&cap->lock, K_FOREVER);
	if (!cap->recording) {
		k_mutex_unlock(&cap->lock);
		return -EALREADY;
	}
	cap->stop_requested = true;
	k_mutex_unlock(&cap->lock);

	(void)k_thread_join(&cap->record_thread, K_FOREVER);

	k_mutex_lock(&cap->lock, K_FOREVER);
	ret = cap->last_error;
	bytes = cap->record_bytes;
	crc = cap->record_crc;
	duration_ms = (uint32_t)MAX(0LL, k_uptime_get() - cap->record_started_ms);

	if (cap->wav_open) {
		int finish_ret = emily_wav_finish(&cap->wav_file,
						  EMILY_AUDIO_RATE_HZ,
						  EMILY_AUDIO_CHANNELS,
						  EMILY_AUDIO_BITS, bytes);
		fs_close(&cap->wav_file);
		cap->wav_open = false;
		if (ret == 0) {
			ret = finish_ret;
		}
	}

	(void)emily_audio_stop(&cap->audio);
	cap->recording = false;

	if (ret == 0) {
		ret = emily_storage_promote_part(cap->wav_part, cap->wav_final);
	}
	if (ret == 0) {
		ret = badge_store_append_event(cap->store, "audio",
					       cap->wav_final, "audio/wav",
					       bytes + 44U, duration_ms, crc,
					       created);
	}
	if (ret < 0) {
		cap->last_error = ret;
	} else {
		cap->last_error = 0;
	}

	k_mutex_unlock(&cap->lock);
	LOG_INF("recording stopped bytes=%u duration=%u ret=%d", bytes,
		duration_ms, ret);
	return ret;
}

void badge_capture_fill_status(struct badge_capture *cap,
			       struct badge_status *status)
{
	if (cap == NULL || status == NULL) {
		return;
	}

	k_mutex_lock(&cap->lock, K_FOREVER);
	status->state = cap->recording ? BADGE_STATE_RECORDING : BADGE_STATE_IDLE;
	status->camera_ready = cap->camera_ready;
	status->camera_probe_only = cap->camera.sensor_ready && !cap->camera_ready;
	status->camera_format = emily_camera_format_name(&cap->camera);
	status->audio_ready = cap->audio_ready;
	status->audio_real = cap->recording ?
				     emily_audio_using_real_input(&cap->audio) :
				     cap->audio_real_ready;
	status->audio_source = cap->recording ?
				       emily_audio_source_name(&cap->audio) :
				       cap->audio_source_ready;
	status->last_error = cap->last_error;
	k_mutex_unlock(&cap->lock);
}

/*
 * Copyright (c) 2026
 * SPDX-License-Identifier: Apache-2.0
 */

#include <emily/audio.h>
#include <emily/camera.h>
#include <emily/storage.h>
#include <emily/ui.h>

#include <errno.h>

#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#define CHUNK_SAMPLES 512U
#define SEGMENT_SECONDS 180U
#define SYNC_SECONDS 5U

K_MSGQ_DEFINE(button_events, sizeof(struct emily_button_event), 8, 4);

struct recorder {
	struct emily_storage storage;
	struct emily_session session;
	struct emily_audio_context audio;
	struct emily_camera_context camera;
	struct fs_file_t wav;
	char wav_final[EMILY_PATH_MAX];
	char wav_part[EMILY_PATH_MAX];
	uint32_t segment_index;
	uint32_t data_bytes;
	uint32_t crc;
	bool recording;
	bool wav_open;
	bool camera_ready;
	int64_t segment_start_ms;
	int64_t next_sync_ms;
};

static struct recorder rec;
static int16_t samples[CHUNK_SAMPLES];

static void button_handler(const struct emily_button_event *event,
			   void *user_data)
{
	struct k_msgq *queue = user_data;

	(void)k_msgq_put(queue, event, K_NO_WAIT);
}

static void set_status(enum emily_ui_status status)
{
	(void)emily_ui_set_status(status);
	(void)emily_ui_play_status(status);
}

static int close_audio_segment(void)
{
	char ref[64];
	char fields[EMILY_JSON_FIELD_MAX];
	int ret;
	int finish_ret;
	int len;

	if (!rec.wav_open) {
		return 0;
	}

	finish_ret = emily_wav_finish(&rec.wav, EMILY_AUDIO_RATE_HZ,
				      EMILY_AUDIO_CHANNELS, EMILY_AUDIO_BITS,
				      rec.data_bytes);
	fs_close(&rec.wav);
	rec.wav_open = false;

	if (finish_ret < 0) {
		return finish_ret;
	}

	ret = emily_storage_promote_part(rec.wav_part, rec.wav_final);
	if (ret < 0) {
		return ret;
	}

	ret = emily_session_audio_ref(rec.segment_index, ref, sizeof(ref));
	if (ret < 0) {
		return ret;
	}

	len = snprintk(fields, sizeof(fields),
		       "\"path\":\"%s\",\"bytes\":%u,\"crc32\":\"%08x\","
		       "\"source\":\"%s\"",
		       ref, rec.data_bytes, rec.crc,
		       emily_audio_source_name(&rec.audio));
	if (len < 0 || (size_t)len >= sizeof(fields)) {
		return -ENAMETOOLONG;
	}

	ret = emily_session_append_event(&rec.session, "audio_segment", fields);
	if (ret == 0) {
		ret = emily_storage_sync_file(&rec.session.timeline);
	}

	printk("audio segment %u closed bytes=%u crc32=%08x ret=%d\n",
	       rec.segment_index, rec.data_bytes, rec.crc, ret);
	return ret;
}

static int open_audio_segment(void)
{
	int ret;

	rec.segment_index++;
	rec.data_bytes = 0U;
	rec.crc = 0U;
	rec.segment_start_ms = k_uptime_get();
	rec.next_sync_ms = rec.segment_start_ms + (SYNC_SECONDS * 1000LL);

	ret = emily_session_audio_path(&rec.session, rec.segment_index, false,
				       rec.wav_final, sizeof(rec.wav_final));
	if (ret < 0) {
		return ret;
	}

	ret = emily_session_audio_path(&rec.session, rec.segment_index, true,
				       rec.wav_part, sizeof(rec.wav_part));
	if (ret < 0) {
		return ret;
	}

	fs_file_t_init(&rec.wav);
	ret = fs_open(&rec.wav, rec.wav_part, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret < 0) {
		return ret;
	}

	ret = emily_wav_begin(&rec.wav, EMILY_AUDIO_RATE_HZ,
			      EMILY_AUDIO_CHANNELS, EMILY_AUDIO_BITS);
	if (ret < 0) {
		fs_close(&rec.wav);
		return ret;
	}

	rec.wav_open = true;
	printk("audio segment %u open: %s\n", rec.segment_index, rec.wav_part);
	return 0;
}

static int capture_photo_event(void)
{
	char photo_final[EMILY_PATH_MAX];
	char photo_part[EMILY_PATH_MAX];
	char meta_final[EMILY_PATH_MAX];
	char meta_part[EMILY_PATH_MAX];
	char ref[64];
	char fields[EMILY_JSON_FIELD_MAX];
	uint32_t index;
	uint32_t bytes = 0U;
	int ret;
	int len;

	if (!rec.camera_ready) {
		return rec.camera.sensor_ready ? -ENOTSUP : -ENODEV;
	}

	index = ++rec.session.photo_index;
	ret = emily_session_photo_path(&rec.session, index, false, photo_final,
				       sizeof(photo_final));
	if (ret < 0) {
		return ret;
	}
	ret = emily_session_photo_path(&rec.session, index, true, photo_part,
				       sizeof(photo_part));
	if (ret < 0) {
		return ret;
	}

	len = snprintk(meta_final, sizeof(meta_final), "%s.txt", photo_final);
	if (len < 0 || (size_t)len >= sizeof(meta_final)) {
		return -ENAMETOOLONG;
	}
	ret = emily_storage_part_path(meta_final, meta_part, sizeof(meta_part));
	if (ret < 0) {
		return ret;
	}

	ret = emily_camera_capture_to_file(&rec.camera, photo_part, meta_part,
					   &bytes);
	if (ret < 0) {
		return ret;
	}

	ret = emily_storage_promote_part(photo_part, photo_final);
	if (ret < 0) {
		return ret;
	}
	ret = emily_storage_promote_part(meta_part, meta_final);
	if (ret < 0) {
		return ret;
	}

	ret = emily_session_photo_ref(index, ref, sizeof(ref));
	if (ret < 0) {
		return ret;
	}

	len = snprintk(fields, sizeof(fields),
		       "\"path\":\"%s\",\"bytes\":%u,\"format\":\"%s\"",
		       ref, bytes, emily_camera_format_name(&rec.camera));
	if (len < 0 || (size_t)len >= sizeof(fields)) {
		return -ENAMETOOLONG;
	}

	ret = emily_session_append_event(&rec.session, "photo", fields);
	if (ret == 0) {
		ret = emily_storage_sync_file(&rec.session.timeline);
	}

	printk("photo %u captured bytes=%u ret=%d\n", index, bytes, ret);
	set_status(EMILY_UI_PHOTO);
	(void)emily_ui_set_status(EMILY_UI_RECORDING);
	return ret;
}

static int append_bookmark_event(void)
{
	int ret = emily_session_append_event(&rec.session, "bookmark", NULL);

	if (ret == 0) {
		ret = emily_storage_sync_file(&rec.session.timeline);
	}

	(void)emily_ui_play_status(EMILY_UI_PHOTO);
	printk("bookmark ret=%d\n", ret);
	return ret;
}

static int start_recording(void)
{
	int ret;

	ret = emily_session_begin(&rec.session, &rec.storage, "meeting");
	if (ret < 0) {
		return ret;
	}

	ret = emily_audio_start(&rec.audio, EMILY_AUDIO_RATE_HZ);
	if (ret < 0) {
		goto fail;
	}

	ret = emily_camera_start(&rec.camera);
	rec.camera_ready = ret == 0 && rec.camera.streaming;
	if (ret < 0) {
		printk("[WARN] camera unavailable (%d); double click will log errors\n",
		       ret);
	} else if (!rec.camera_ready) {
		printk("[WARN] camera sensor detected as %s; photo capture disabled\n",
		       emily_camera_format_name(&rec.camera));
	}

	rec.segment_index = 0U;
	ret = open_audio_segment();
	if (ret < 0) {
		goto fail;
	}

	rec.recording = true;
	set_status(EMILY_UI_RECORDING);
	printk("recording started session=%s\n", rec.session.id);
	return 0;

fail:
	(void)emily_audio_stop(&rec.audio);
	(void)emily_camera_stop(&rec.camera);
	(void)emily_session_write_state(&rec.session, EMILY_SESSION_ERROR,
					"start failed");
	(void)emily_session_close(&rec.session);
	rec.camera_ready = false;
	rec.recording = false;
	return ret;
}

static int stop_recording(void)
{
	int ret;

	ret = close_audio_segment();
	(void)emily_audio_stop(&rec.audio);
	(void)emily_camera_stop(&rec.camera);
	rec.camera_ready = false;

	if (ret == 0) {
		ret = emily_session_finalize(&rec.session);
	}
	if (ret < 0) {
		(void)emily_session_write_state(&rec.session,
						EMILY_SESSION_ERROR,
						"stop failed");
	}

	rec.recording = false;
	set_status(ret == 0 ? EMILY_UI_SAVED : EMILY_UI_ERROR);
	printk("recording stopped ret=%d session=%s\n", ret, rec.session.id);
	return ret;
}

static void handle_button_event(const struct emily_button_event *event)
{
	int ret = 0;

	printk("button event: %s at %lld ms\n",
	       emily_button_event_name(event->type), event->uptime_ms);

	if (event->type == EMILY_BUTTON_LONG_PRESS) {
		ret = rec.recording ? stop_recording() : start_recording();
	} else if (rec.recording && event->type == EMILY_BUTTON_SHORT_PRESS) {
		ret = append_bookmark_event();
	} else if (rec.recording && event->type == EMILY_BUTTON_DOUBLE_CLICK) {
		ret = capture_photo_event();
	} else {
		printk("button event ignored while idle\n");
	}

	if (ret < 0) {
		printk("[ERROR] button action failed (%d)\n", ret);
		set_status(EMILY_UI_ERROR);
	}
}

static int record_once(void)
{
	size_t got = 0U;
	size_t bytes;
	int64_t now;
	int ret;

	ret = emily_audio_read(&rec.audio, samples, ARRAY_SIZE(samples), &got);
	if (ret < 0) {
		return ret;
	}

	bytes = got * sizeof(samples[0]);
	ret = emily_storage_write_all(&rec.wav, samples, bytes);
	if (ret < 0) {
		return ret;
	}

	rec.crc = emily_crc32_update(rec.crc, samples, bytes);
	rec.data_bytes += bytes;
	now = k_uptime_get();

	if (now >= rec.next_sync_ms) {
		(void)emily_storage_sync_file(&rec.wav);
		(void)emily_storage_sync_file(&rec.session.timeline);
		rec.next_sync_ms += (SYNC_SECONDS * 1000LL);
	}

	if ((now - rec.segment_start_ms) >= (SEGMENT_SECONDS * 1000LL)) {
		ret = close_audio_segment();
		if (ret == 0) {
			ret = open_audio_segment();
		}
	}

	return ret;
}

int main(void)
{
	struct emily_button_event event;
	int ret;

	printk("\n=== Emily AI Badge MVP ===\n");
	printk("Long press: start/stop. Short press: bookmark. Double click: photo.\n");

	ret = emily_ui_init(button_handler, &button_events);
	printk("ui init ret=%d\n", ret);
	set_status(EMILY_UI_READY);

	ret = emily_storage_mount(&rec.storage);
	printk("storage mount ret=%d root=%s\n", ret, CONFIG_EMILY_SESSION_ROOT);
	if (ret < 0) {
		set_status(EMILY_UI_ERROR);
		return 0;
	}

	while (true) {
		if (!rec.recording) {
			ret = k_msgq_get(&button_events, &event, K_FOREVER);
			if (ret == 0) {
				handle_button_event(&event);
			}
			continue;
		}

		while (k_msgq_get(&button_events, &event, K_NO_WAIT) == 0) {
			handle_button_event(&event);
		}
		if (!rec.recording) {
			continue;
		}

		ret = record_once();
		if (ret < 0) {
			printk("[ERROR] recording loop failed (%d)\n", ret);
			(void)emily_session_write_state(&rec.session,
							EMILY_SESSION_ERROR,
							"record loop failed");
			(void)close_audio_segment();
			(void)emily_audio_stop(&rec.audio);
			(void)emily_camera_stop(&rec.camera);
			rec.recording = false;
			set_status(EMILY_UI_ERROR);
		}
	}

	return 0;
}

/*
 * Copyright (c) 2026
 * SPDX-License-Identifier: Apache-2.0
 */

#include <emily/storage.h>

#include <errno.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/rtc.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

LOG_MODULE_REGISTER(emily_storage, CONFIG_EMILY_KIT_LOG_LEVEL);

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

int emily_storage_mount(struct emily_storage *storage)
{
	int ret;

	if (storage == NULL) {
		return -EINVAL;
	}

	if (storage->mounted) {
		return 0;
	}

#if defined(CONFIG_FAT_FILESYSTEM_ELM)
	memset(storage, 0, sizeof(*storage));
	storage->mount.type = FS_FATFS;
	storage->mount.fs_data = &storage->fat_fs;
	storage->mount.mnt_point = CONFIG_EMILY_STORAGE_MOUNT_POINT;

	ret = fs_mount(&storage->mount);
	if (ret == 0 || ret == -EALREADY) {
		storage->mounted = true;
		return 0;
	}

	return ret;
#else
	ARG_UNUSED(ret);
	return -ENOTSUP;
#endif
}

int emily_storage_unmount(struct emily_storage *storage)
{
	int ret;

	if (storage == NULL || !storage->mounted) {
		return 0;
	}

	ret = fs_unmount(&storage->mount);
	if (ret == 0) {
		storage->mounted = false;
	}

	return ret;
}

int emily_storage_ensure_dir(const char *path)
{
	int ret = fs_mkdir(path);

	if (ret == -EEXIST) {
		return 0;
	}

	return ret;
}

int emily_storage_write_all(struct fs_file_t *file, const void *data, size_t len)
{
	const uint8_t *p = data;

	while (len > 0U) {
		ssize_t wrote = fs_write(file, p, len);

		if (wrote < 0) {
			return (int)wrote;
		}
		if (wrote == 0) {
			return -EIO;
		}

		p += wrote;
		len -= (size_t)wrote;
	}

	return 0;
}

int emily_storage_sync_file(struct fs_file_t *file)
{
	return fs_sync(file);
}

int emily_storage_part_path(const char *final_path, char *part_path,
			    size_t part_path_len)
{
	return checked_snprintk(part_path, part_path_len, "%s.part", final_path) < 0 ?
		       -ENAMETOOLONG :
		       0;
}

int emily_storage_promote_part(const char *part_path, const char *final_path)
{
	int ret;

	ret = fs_unlink(final_path);
	if (ret < 0 && ret != -ENOENT) {
		return ret;
	}

	return fs_rename(part_path, final_path);
}

int emily_storage_write_file_part(const char *final_path, const void *data,
				  size_t len)
{
	struct fs_file_t file;
	char part_path[EMILY_PATH_MAX];
	int ret;

	ret = emily_storage_part_path(final_path, part_path, sizeof(part_path));
	if (ret < 0) {
		return ret;
	}

	fs_file_t_init(&file);
	ret = fs_open(&file, part_path, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret < 0) {
		return ret;
	}

	ret = emily_storage_write_all(&file, data, len);
	if (ret == 0) {
		ret = emily_storage_sync_file(&file);
	}

	fs_close(&file);
	if (ret < 0) {
		return ret;
	}

	return emily_storage_promote_part(part_path, final_path);
}

uint32_t emily_crc32_update(uint32_t crc, const void *data, size_t len)
{
	return crc32_ieee_update(crc, data, len);
}

static void put_le16(uint8_t *p, uint16_t value)
{
	sys_put_le16(value, p);
}

static void put_le32(uint8_t *p, uint32_t value)
{
	sys_put_le32(value, p);
}

int emily_wav_write_header(struct fs_file_t *file, uint32_t sample_rate,
			   uint16_t channels, uint16_t bits_per_sample,
			   uint32_t data_bytes)
{
	uint8_t hdr[44] = {0};
	const uint32_t byte_rate = sample_rate * channels *
				   (bits_per_sample / 8U);
	const uint16_t block_align = channels * (bits_per_sample / 8U);

	memcpy(&hdr[0], "RIFF", 4);
	put_le32(&hdr[4], 36U + data_bytes);
	memcpy(&hdr[8], "WAVE", 4);
	memcpy(&hdr[12], "fmt ", 4);
	put_le32(&hdr[16], 16U);
	put_le16(&hdr[20], 1U);
	put_le16(&hdr[22], channels);
	put_le32(&hdr[24], sample_rate);
	put_le32(&hdr[28], byte_rate);
	put_le16(&hdr[32], block_align);
	put_le16(&hdr[34], bits_per_sample);
	memcpy(&hdr[36], "data", 4);
	put_le32(&hdr[40], data_bytes);

	return emily_storage_write_all(file, hdr, sizeof(hdr));
}

int emily_wav_begin(struct fs_file_t *file, uint32_t sample_rate,
		    uint16_t channels, uint16_t bits_per_sample)
{
	return emily_wav_write_header(file, sample_rate, channels, bits_per_sample,
				      0);
}

int emily_wav_finish(struct fs_file_t *file, uint32_t sample_rate,
		     uint16_t channels, uint16_t bits_per_sample,
		     uint32_t data_bytes)
{
	int ret = fs_seek(file, 0, FS_SEEK_SET);

	if (ret < 0) {
		return ret;
	}

	ret = emily_wav_write_header(file, sample_rate, channels, bits_per_sample,
				     data_bytes);
	if (ret < 0) {
		return ret;
	}

	return emily_storage_sync_file(file);
}

const char *emily_session_state_name(enum emily_session_state state)
{
	switch (state) {
	case EMILY_SESSION_RECORDING:
		return "recording";
	case EMILY_SESSION_FINALIZING:
		return "finalizing";
	case EMILY_SESSION_FINALIZED:
		return "finalized";
	case EMILY_SESSION_SYNCING:
		return "syncing";
	case EMILY_SESSION_SYNCED:
		return "synced";
	case EMILY_SESSION_PARTIAL:
		return "partial";
	case EMILY_SESSION_ERROR:
		return "error";
	default:
		return "unknown";
	}
}

static void make_session_id(char *id, size_t id_len)
{
#if defined(CONFIG_RTC) && DT_HAS_CHOSEN(zephyr_rtc)
	const struct device *rtc = DEVICE_DT_GET(DT_CHOSEN(zephyr_rtc));
	struct rtc_time tm;

	if (device_is_ready(rtc) && rtc_get_time(rtc, &tm) == 0) {
		(void)checked_snprintk(id, id_len, "%04d%02d%02d_%02d%02d%02d",
				       tm.tm_year + 1900, tm.tm_mon + 1,
				       tm.tm_mday, tm.tm_hour, tm.tm_min,
				       tm.tm_sec);
		return;
	}
#endif

	(void)checked_snprintk(id, id_len, "up_%lld", k_uptime_get());
}

static int create_unique_session_dir(struct emily_session *session)
{
	char base_id[EMILY_SESSION_ID_MAX];
	int ret;

	strncpy(base_id, session->id, sizeof(base_id));
	base_id[sizeof(base_id) - 1U] = '\0';

	for (uint32_t i = 0U; i < 100U; i++) {
		if (i == 0U) {
			ret = checked_snprintk(session->id, sizeof(session->id),
					       "%s", base_id);
		} else {
			ret = checked_snprintk(session->id, sizeof(session->id),
					       "%s_%02u", base_id, i);
		}
		if (ret < 0) {
			return ret;
		}

		ret = checked_snprintk(session->dir, sizeof(session->dir),
				       "%s/%s", CONFIG_EMILY_SESSION_ROOT,
				       session->id);
		if (ret < 0) {
			return ret;
		}

		ret = fs_mkdir(session->dir);
		if (ret == 0) {
			return 0;
		}
		if (ret != -EEXIST) {
			return ret;
		}
	}

	return -EEXIST;
}

static int ensure_session_dirs(const struct emily_session *session)
{
	char path[EMILY_PATH_MAX];
	int ret;

	ret = emily_storage_ensure_dir(CONFIG_EMILY_SESSION_ROOT);
	if (ret < 0) {
		return ret;
	}

	ret = checked_snprintk(path, sizeof(path), "%s/raw", session->dir);
	if (ret < 0) {
		return ret;
	}
	ret = emily_storage_ensure_dir(path);
	if (ret < 0) {
		return ret;
	}

	ret = checked_snprintk(path, sizeof(path), "%s/raw/audio", session->dir);
	if (ret < 0) {
		return ret;
	}
	ret = emily_storage_ensure_dir(path);
	if (ret < 0) {
		return ret;
	}

	ret = checked_snprintk(path, sizeof(path), "%s/raw/images", session->dir);
	if (ret < 0) {
		return ret;
	}

	return emily_storage_ensure_dir(path);
}

int emily_session_write_state(struct emily_session *session,
			      enum emily_session_state state,
			      const char *error)
{
	char path[EMILY_PATH_MAX];
	char body[512];
	const int64_t now = k_uptime_get();
	int ret;

	if (session == NULL) {
		return -EINVAL;
	}

	session->state = state;
	ret = checked_snprintk(path, sizeof(path), "%s/session_state.json",
			       session->dir);
	if (ret < 0) {
		return ret;
	}

	ret = checked_snprintk(
		body, sizeof(body),
		"{\n"
		"  \"schema_version\": \"aibundle.raw.v0.1\",\n"
		"  \"session_id\": \"%s\",\n"
		"  \"mode\": \"%s\",\n"
		"  \"state\": \"%s\",\n"
		"  \"started_monotonic_ms\": %lld,\n"
		"  \"updated_monotonic_ms\": %lld,\n"
		"  \"error\": \"%s\"\n"
		"}\n",
		session->id, session->mode, emily_session_state_name(state),
		session->start_uptime_ms, now, error == NULL ? "" : error);
	if (ret < 0) {
		return ret;
	}

	return emily_storage_write_file_part(path, body, (size_t)ret);
}

int emily_session_append_event(struct emily_session *session, const char *type,
			       const char *json_fields)
{
	char line[384];
	int64_t t_ms;
	int len;

	if (session == NULL || type == NULL) {
		return -EINVAL;
	}
	if (!session->timeline_open) {
		return -EIO;
	}

	t_ms = k_uptime_get() - session->start_uptime_ms;
	if (json_fields != NULL && json_fields[0] != '\0') {
		len = checked_snprintk(line, sizeof(line),
				       "{\"t_ms\":%lld,\"type\":\"%s\",%s}\n",
				       t_ms, type, json_fields);
	} else {
		len = checked_snprintk(line, sizeof(line),
				       "{\"t_ms\":%lld,\"type\":\"%s\"}\n",
				       t_ms, type);
	}
	if (len < 0) {
		return len;
	}

	return emily_storage_write_all(&session->timeline, line, (size_t)len);
}

int emily_session_begin(struct emily_session *session,
			struct emily_storage *storage, const char *mode)
{
	char path[EMILY_PATH_MAX];
	int ret;

	if (session == NULL || storage == NULL || !storage->mounted) {
		return -EINVAL;
	}

	memset(session, 0, sizeof(*session));
	session->storage = storage;
	session->state = EMILY_SESSION_RECORDING;
	session->start_uptime_ms = k_uptime_get();
	make_session_id(session->id, sizeof(session->id));
	(void)checked_snprintk(session->mode, sizeof(session->mode), "%s",
			       mode == NULL ? "meeting" : mode);

	ret = emily_storage_ensure_dir(CONFIG_EMILY_SESSION_ROOT);
	if (ret < 0) {
		return ret;
	}

	ret = create_unique_session_dir(session);
	if (ret < 0) {
		return ret;
	}

	ret = ensure_session_dirs(session);
	if (ret < 0) {
		return ret;
	}

	ret = checked_snprintk(path, sizeof(path), "%s/timeline.jsonl",
			       session->dir);
	if (ret < 0) {
		return ret;
	}

	fs_file_t_init(&session->timeline);
	ret = fs_open(&session->timeline, path,
		      FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret < 0) {
		return ret;
	}
	session->timeline_open = true;

	ret = emily_session_write_state(session, EMILY_SESSION_RECORDING, NULL);
	if (ret < 0) {
		(void)emily_session_close(session);
		return ret;
	}

	ret = emily_session_append_event(session, "session_start",
					 "\"schema_version\":\"aibundle.raw.v0.1\"");
	if (ret == 0) {
		ret = emily_storage_sync_file(&session->timeline);
	}
	if (ret < 0) {
		(void)emily_session_close(session);
		return ret;
	}

	LOG_INF("session started id=%s dir=%s", session->id, session->dir);
	return ret;
}

int emily_session_audio_ref(uint32_t index, char *path, size_t path_len)
{
	return checked_snprintk(path, path_len, "raw/audio/audio_%04u.wav",
				index) < 0 ?
		       -ENAMETOOLONG :
		       0;
}

int emily_session_audio_path(const struct emily_session *session,
			     uint32_t index, bool part, char *path,
			     size_t path_len)
{
	char final_path[EMILY_PATH_MAX];
	char ref[64];
	int ret;

	if (session == NULL) {
		return -EINVAL;
	}

	ret = emily_session_audio_ref(index, ref, sizeof(ref));
	if (ret < 0) {
		return ret;
	}

	ret = checked_snprintk(final_path, sizeof(final_path), "%s/%s",
			       session->dir, ref);
	if (ret < 0) {
		return ret;
	}

	if (part) {
		return emily_storage_part_path(final_path, path, path_len);
	}

	ret = checked_snprintk(path, path_len, "%s", final_path);
	return ret < 0 ? ret : 0;
}

int emily_session_photo_ref(uint32_t index, char *path, size_t path_len)
{
	return checked_snprintk(path, path_len, "raw/images/photo_%04u.raw",
				index) < 0 ?
		       -ENAMETOOLONG :
		       0;
}

int emily_session_photo_path(const struct emily_session *session,
			     uint32_t index, bool part, char *path,
			     size_t path_len)
{
	char final_path[EMILY_PATH_MAX];
	char ref[64];
	int ret;

	if (session == NULL) {
		return -EINVAL;
	}

	ret = emily_session_photo_ref(index, ref, sizeof(ref));
	if (ret < 0) {
		return ret;
	}

	ret = checked_snprintk(final_path, sizeof(final_path), "%s/%s",
			       session->dir, ref);
	if (ret < 0) {
		return ret;
	}

	if (part) {
		return emily_storage_part_path(final_path, path, path_len);
	}

	ret = checked_snprintk(path, path_len, "%s", final_path);
	return ret < 0 ? ret : 0;
}

static int write_manifest(struct emily_session *session)
{
	char path[EMILY_PATH_MAX];
	char body[640];
	int ret;

	ret = checked_snprintk(path, sizeof(path), "%s/manifest.json",
			       session->dir);
	if (ret < 0) {
		return ret;
	}

	ret = checked_snprintk(
		body, sizeof(body),
		"{\n"
		"  \"schema_version\": \"aibundle.raw.v0.1\",\n"
		"  \"session_id\": \"%s\",\n"
		"  \"mode\": \"%s\",\n"
		"  \"state\": \"%s\",\n"
		"  \"session_state\": \"session_state.json\",\n"
		"  \"timeline\": \"timeline.jsonl\",\n"
		"  \"raw_audio_dir\": \"raw/audio\",\n"
		"  \"raw_images_dir\": \"raw/images\"\n"
		"}\n",
		session->id, session->mode,
		emily_session_state_name(session->state));
	if (ret < 0) {
		return ret;
	}

	return emily_storage_write_file_part(path, body, (size_t)ret);
}

int emily_session_finalize(struct emily_session *session)
{
	int ret;

	if (session == NULL) {
		return -EINVAL;
	}

	ret = emily_session_write_state(session, EMILY_SESSION_FINALIZING, NULL);
	if (ret < 0) {
		return ret;
	}

	ret = emily_session_append_event(session, "session_end", NULL);
	if (ret < 0) {
		(void)emily_session_write_state(session, EMILY_SESSION_ERROR,
						"timeline append failed");
		return ret;
	}

	if (session->timeline_open) {
		ret = emily_storage_sync_file(&session->timeline);
		fs_close(&session->timeline);
		session->timeline_open = false;
		if (ret < 0) {
			(void)emily_session_write_state(session,
							EMILY_SESSION_ERROR,
							"timeline sync failed");
			return ret;
		}
	}

	session->state = EMILY_SESSION_FINALIZED;
	ret = write_manifest(session);
	if (ret < 0) {
		(void)emily_session_write_state(session, EMILY_SESSION_ERROR,
						"manifest write failed");
		return ret;
	}

	ret = emily_session_write_state(session, EMILY_SESSION_FINALIZED, NULL);
	if (ret == 0) {
		LOG_INF("session finalized id=%s", session->id);
	}

	return ret;
}

int emily_session_close(struct emily_session *session)
{
	if (session == NULL) {
		return 0;
	}

	if (session->timeline_open) {
		(void)emily_storage_sync_file(&session->timeline);
		fs_close(&session->timeline);
		session->timeline_open = false;
	}

	return 0;
}

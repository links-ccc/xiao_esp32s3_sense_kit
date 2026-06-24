/*
 * Copyright (c) 2026
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef EMILY_STORAGE_H_
#define EMILY_STORAGE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/fs/fs.h>

#if defined(CONFIG_FAT_FILESYSTEM_ELM)
#include <ff.h>
#else
typedef struct emily_fatfs_unavailable FATFS;
#endif

#define EMILY_PATH_MAX 160U
#define EMILY_SESSION_ID_MAX 32U
#define EMILY_SESSION_MODE_MAX 24U
#define EMILY_JSON_FIELD_MAX 224U

enum emily_session_state {
	EMILY_SESSION_RECORDING,
	EMILY_SESSION_FINALIZING,
	EMILY_SESSION_FINALIZED,
	EMILY_SESSION_SYNCING,
	EMILY_SESSION_SYNCED,
	EMILY_SESSION_PARTIAL,
	EMILY_SESSION_ERROR,
};

struct emily_storage {
#if defined(CONFIG_FAT_FILESYSTEM_ELM)
	FATFS fat_fs;
#endif
	struct fs_mount_t mount;
	bool mounted;
};

struct emily_session {
	struct emily_storage *storage;
	char id[EMILY_SESSION_ID_MAX];
	char mode[EMILY_SESSION_MODE_MAX];
	char dir[EMILY_PATH_MAX];
	struct fs_file_t timeline;
	enum emily_session_state state;
	int64_t start_uptime_ms;
	uint32_t audio_index;
	uint32_t photo_index;
	bool timeline_open;
};

int emily_storage_mount(struct emily_storage *storage);
int emily_storage_unmount(struct emily_storage *storage);
int emily_storage_ensure_dir(const char *path);
int emily_storage_write_all(struct fs_file_t *file, const void *data, size_t len);
int emily_storage_sync_file(struct fs_file_t *file);
int emily_storage_part_path(const char *final_path, char *part_path,
			    size_t part_path_len);
int emily_storage_promote_part(const char *part_path, const char *final_path);
int emily_storage_write_file_part(const char *final_path, const void *data,
				  size_t len);

uint32_t emily_crc32_update(uint32_t crc, const void *data, size_t len);

int emily_wav_write_header(struct fs_file_t *file, uint32_t sample_rate,
			   uint16_t channels, uint16_t bits_per_sample,
			   uint32_t data_bytes);
int emily_wav_begin(struct fs_file_t *file, uint32_t sample_rate,
		    uint16_t channels, uint16_t bits_per_sample);
int emily_wav_finish(struct fs_file_t *file, uint32_t sample_rate,
		     uint16_t channels, uint16_t bits_per_sample,
		     uint32_t data_bytes);

const char *emily_session_state_name(enum emily_session_state state);
int emily_session_begin(struct emily_session *session,
			struct emily_storage *storage, const char *mode);
int emily_session_write_state(struct emily_session *session,
			      enum emily_session_state state,
			      const char *error);
int emily_session_append_event(struct emily_session *session, const char *type,
			       const char *json_fields);
int emily_session_audio_path(const struct emily_session *session,
			     uint32_t index, bool part, char *path,
			     size_t path_len);
int emily_session_audio_ref(uint32_t index, char *path, size_t path_len);
int emily_session_photo_path(const struct emily_session *session,
			     uint32_t index, bool part, char *path,
			     size_t path_len);
int emily_session_photo_ref(uint32_t index, char *path, size_t path_len);
int emily_session_finalize(struct emily_session *session);
int emily_session_close(struct emily_session *session);

#endif /* EMILY_STORAGE_H_ */

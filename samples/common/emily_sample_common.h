/*
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef EMILY_SAMPLE_COMMON_H_
#define EMILY_SAMPLE_COMMON_H_

#include <stddef.h>
#include <stdint.h>

#include <zephyr/fs/fs.h>

#if defined(CONFIG_FAT_FILESYSTEM_ELM)
#include <ff.h>
#else
typedef struct emily_fatfs_unavailable FATFS;
#endif

#define EMILY_SD_MOUNT "/SD:"
#define EMILY_DATA_DIR EMILY_SD_MOUNT "/emily"
#define EMILY_AUDIO_RATE_HZ 16000U
#define EMILY_AUDIO_BITS 16U
#define EMILY_AUDIO_CHANNELS 1U

void emily_banner(const char *sample_name);
void emily_host_printf(const char *fmt, ...);
void emily_result(const char *name, int ret);

int emily_mount_sd(FATFS *fat_fs, struct fs_mount_t *mount);
int emily_unmount_sd(struct fs_mount_t *mount);
int emily_ensure_dir(const char *path);
int emily_open_file(struct fs_file_t *file, const char *path, fs_mode_t flags);
int emily_close_file(struct fs_file_t *file);
int emily_write_all(struct fs_file_t *file, const void *data, size_t len);
int emily_sync_file(struct fs_file_t *file);

void emily_fill_pattern(uint8_t *buf, size_t len, uint32_t seed);
uint32_t emily_crc32_update(uint32_t crc, const void *data, size_t len);

int emily_wav_write_header(struct fs_file_t *file, uint32_t sample_rate,
			   uint16_t channels, uint16_t bits_per_sample,
			   uint32_t data_bytes);
int emily_wav_begin(struct fs_file_t *file, uint32_t sample_rate,
		    uint16_t channels, uint16_t bits_per_sample);
int emily_wav_finish(struct fs_file_t *file, uint32_t sample_rate,
		     uint16_t channels, uint16_t bits_per_sample,
		     uint32_t data_bytes);

#endif /* EMILY_SAMPLE_COMMON_H_ */

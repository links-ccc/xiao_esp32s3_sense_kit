/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "emily_audio.h"
#include "emily_sample_common.h"

#include <stdio.h>

#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#define TOTAL_SECONDS 1800U
#define SEGMENT_SECONDS 300U
#define CHUNK_SAMPLES 512U
#define SYNC_SECONDS 5U

static int write_manifest_line(struct fs_file_t *manifest, uint32_t segment,
			       const char *path, uint32_t bytes, uint32_t crc,
			       const char *source, int64_t start_ms,
			       int64_t end_ms)
{
	char line[192];
	int len = snprintk(line, sizeof(line), "%u,%s,%u,%08x,%s,%lld,%lld\n",
			   segment, path, bytes, crc, source, start_ms, end_ms);

	return emily_write_all(manifest, line, len);
}

int main(void)
{
	FATFS fat_fs;
	struct fs_mount_t mount;
	struct fs_file_t wav;
	struct fs_file_t manifest;
	struct emily_audio_context audio;
	int16_t samples[CHUNK_SAMPLES];
	char path[96];
	int ret;

	emily_banner("02 WAV segment record");

	ret = emily_mount_sd(&fat_fs, &mount);
	emily_result("SD mount", ret);
	if (ret < 0) {
		return 0;
	}

	ret = emily_ensure_dir(EMILY_DATA_DIR);
	emily_result("create data dir", ret);
	if (ret < 0) {
		return 0;
	}

	fs_file_t_init(&manifest);
	ret = fs_open(&manifest, EMILY_DATA_DIR "/wav_manifest.csv",
		      FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret < 0) {
		emily_result("open manifest", ret);
		return 0;
	}
	(void)emily_write_all(&manifest,
			      "segment,path,bytes,crc32,audio_source,start_ms,end_ms\n",
			      56);

	ret = emily_audio_start(&audio, EMILY_AUDIO_RATE_HZ);
	emily_result("audio start", ret);
	if (ret < 0) {
		return 0;
	}

	const uint32_t segment_count = TOTAL_SECONDS / SEGMENT_SECONDS;

	for (uint32_t seg = 0; seg < segment_count; seg++) {
		uint32_t data_bytes = 0U;
		uint32_t crc = 0U;
		int64_t start_ms = k_uptime_get();
		int64_t end_ms = start_ms + ((int64_t)SEGMENT_SECONDS * 1000LL);
		int64_t next_sync_ms = start_ms + ((int64_t)SYNC_SECONDS * 1000LL);

		snprintk(path, sizeof(path), EMILY_DATA_DIR "/rec_%03u.wav", seg);
		fs_file_t_init(&wav);
		ret = fs_open(&wav, path, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
		if (ret < 0) {
			emily_result("open wav", ret);
			break;
		}
		ret = emily_wav_begin(&wav, EMILY_AUDIO_RATE_HZ,
				      EMILY_AUDIO_CHANNELS, EMILY_AUDIO_BITS);
		if (ret < 0) {
			emily_result("write wav header", ret);
			fs_close(&wav);
			break;
		}

		printk("segment %u start: %s\n", seg, path);
		while (k_uptime_get() < end_ms) {
			size_t got = 0U;
			size_t bytes;

			ret = emily_audio_read(&audio, samples, ARRAY_SIZE(samples), &got);
			if (ret < 0) {
				break;
			}

			bytes = got * sizeof(samples[0]);
			ret = emily_write_all(&wav, samples, bytes);
			if (ret < 0) {
				break;
			}

			crc = emily_crc32_update(crc, samples, bytes);
			data_bytes += bytes;

			if (k_uptime_get() >= next_sync_ms) {
				ret = emily_sync_file(&wav);
				if (ret < 0) {
					break;
				}
				next_sync_ms += ((int64_t)SYNC_SECONDS * 1000LL);
			}
		}

		int finish_ret = emily_wav_finish(&wav, EMILY_AUDIO_RATE_HZ,
						  EMILY_AUDIO_CHANNELS,
						  EMILY_AUDIO_BITS, data_bytes);
		fs_close(&wav);

		if (ret == 0) {
			ret = finish_ret;
		}

		int64_t actual_end_ms = k_uptime_get();
		(void)write_manifest_line(&manifest, seg, path, data_bytes, crc,
					  emily_audio_source_name(&audio),
					  start_ms, actual_end_ms);
		(void)emily_sync_file(&manifest);
		printk("segment %u done bytes=%u crc32=%08x ret=%d\n",
		       seg, data_bytes, crc, ret);

		if (ret < 0) {
			break;
		}
	}

	(void)emily_audio_stop(&audio);
	(void)emily_sync_file(&manifest);
	fs_close(&manifest);
	(void)emily_unmount_sd(&mount);

	printk("02 complete\n");
	return 0;
}

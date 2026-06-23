/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "emily_audio.h"
#include "emily_camera.h"
#include "emily_sample_common.h"

#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#define TEST_SECONDS 180U
#define PHOTO_COUNT 10U
#define CHUNK_SAMPLES 512U
#define SYNC_SECONDS 5U
#define PHOTO_EXT (IS_ENABLED(CONFIG_EMILY_CAMERA_JPEG) ? "jpg" : "raw")

int main(void)
{
	FATFS fat_fs;
	struct fs_mount_t mount;
	struct fs_file_t wav;
	struct fs_file_t log;
	struct emily_audio_context audio;
	struct emily_camera_context camera;
	int16_t samples[CHUNK_SAMPLES];
	uint32_t data_bytes = 0U;
	uint32_t crc = 0U;
	uint32_t photo_index = 0U;
	int64_t start_ms;
	int64_t end_ms;
	int64_t next_photo_ms;
	int64_t next_sync_ms;
	int64_t last_audio_write_ms;
	int64_t max_audio_gap_ms = 0;
	int64_t max_photo_latency_ms = 0;
	int ret;

	emily_banner("03 record photo stress");

	ret = emily_mount_sd(&fat_fs, &mount);
	emily_result("SD mount", ret);
	if (ret < 0) {
		return 0;
	}
	(void)emily_ensure_dir(EMILY_DATA_DIR);

	fs_file_t_init(&log);
	ret = fs_open(&log, EMILY_DATA_DIR "/photo_stress.csv",
		      FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret < 0) {
		emily_result("open stress log", ret);
		return 0;
	}
	(void)emily_write_all(&log,
			      "event,index,uptime_ms,latency_ms,audio_gap_ms,bytes,crc32\n",
			      61);

	fs_file_t_init(&wav);
	ret = fs_open(&wav, EMILY_DATA_DIR "/photo_stress.wav",
		      FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret < 0) {
		emily_result("open wav", ret);
		return 0;
	}
	(void)emily_wav_begin(&wav, EMILY_AUDIO_RATE_HZ,
			      EMILY_AUDIO_CHANNELS, EMILY_AUDIO_BITS);

	ret = emily_audio_start(&audio, EMILY_AUDIO_RATE_HZ);
	emily_result("audio start", ret);
	if (ret < 0) {
		return 0;
	}

	ret = emily_camera_start(&camera);
	emily_result("camera start", ret);
	if (ret < 0) {
		printk("[WARN] continuing audio-only stress because camera is unavailable\n");
	} else if (!camera.streaming) {
		printk("[INFO] camera sensor detected as %s; photo capture disabled\n",
		       emily_camera_format_name(&camera));
	}

	start_ms = k_uptime_get();
	end_ms = start_ms + ((int64_t)TEST_SECONDS * 1000LL);
	next_photo_ms = start_ms + 5000LL;
	next_sync_ms = start_ms + ((int64_t)SYNC_SECONDS * 1000LL);
	last_audio_write_ms = start_ms;

	while (k_uptime_get() < end_ms) {
		size_t got = 0U;
		size_t bytes;
		int64_t before_read_ms = k_uptime_get();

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

		int64_t after_write_ms = k_uptime_get();
		int64_t gap_ms = after_write_ms - last_audio_write_ms;

		if (gap_ms > max_audio_gap_ms) {
			max_audio_gap_ms = gap_ms;
		}
		last_audio_write_ms = after_write_ms;

		if (photo_index < PHOTO_COUNT && after_write_ms >= next_photo_ms &&
		    camera.streaming) {
			char raw_path[96];
			char meta_path[96];
			uint32_t photo_bytes = 0U;
			int64_t photo_start = k_uptime_get();

			snprintk(raw_path, sizeof(raw_path),
				 EMILY_DATA_DIR "/stress_photo_%02u.%s", photo_index,
				 PHOTO_EXT);
			snprintk(meta_path, sizeof(meta_path),
				 EMILY_DATA_DIR "/stress_photo_%02u.txt", photo_index);

			ret = emily_camera_capture_to_file(&camera, raw_path,
							   meta_path, &photo_bytes);
			int64_t latency = k_uptime_get() - photo_start;

			if (latency > max_photo_latency_ms) {
				max_photo_latency_ms = latency;
			}

			char line[160];
			int len = snprintk(line, sizeof(line),
					   "photo,%u,%lld,%lld,%lld,%u,%08x\n",
					   photo_index, k_uptime_get(), latency,
					   gap_ms, photo_bytes, crc);
			(void)emily_write_all(&log, line, len);
			(void)emily_sync_file(&log);

			printk("photo %u ret=%d latency=%lld ms audio_gap=%lld ms bytes=%u\n",
			       photo_index, ret, latency, gap_ms, photo_bytes);
			photo_index++;
			next_photo_ms += ((int64_t)TEST_SECONDS * 1000LL) / (PHOTO_COUNT + 1U);

			if (ret < 0) {
				break;
			}
		}

		if (after_write_ms >= next_sync_ms) {
			(void)emily_sync_file(&wav);
			next_sync_ms += ((int64_t)SYNC_SECONDS * 1000LL);
		}

		ARG_UNUSED(before_read_ms);
	}

	(void)emily_wav_finish(&wav, EMILY_AUDIO_RATE_HZ,
			       EMILY_AUDIO_CHANNELS, EMILY_AUDIO_BITS, data_bytes);
	fs_close(&wav);

	ret = emily_camera_wait_async(&camera);
	if (ret < 0) {
		printk("[FAIL] camera async write (%d)\n", ret);
	}

	char line[160];
	int len = snprintk(line, sizeof(line),
			   "summary,%u,%lld,%lld,%lld,%u,%08x\n",
			   photo_index, k_uptime_get(), max_photo_latency_ms,
			   max_audio_gap_ms, data_bytes, crc);
	(void)emily_write_all(&log, line, len);
	(void)emily_sync_file(&log);
	fs_close(&log);

	(void)emily_camera_stop(&camera);
	(void)emily_audio_stop(&audio);
	(void)emily_unmount_sd(&mount);

	printk("03 complete photos=%u max_photo_latency_ms=%lld max_audio_gap_ms=%lld bytes=%u crc32=%08x\n",
	       photo_index, max_photo_latency_ms, max_audio_gap_ms, data_bytes, crc);
	return 0;
}

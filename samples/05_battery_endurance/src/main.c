/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "emily_audio.h"
#include "emily_camera.h"
#include "emily_sample_common.h"

#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/printk.h>

#define ENDURANCE_SECONDS CONFIG_EMILY_ENDURANCE_SECONDS
#define SEGMENT_SECONDS 300U
#define PHOTO_INTERVAL_SECONDS 60U
#define SYNC_SECONDS 5U
#define CHUNK_SAMPLES 512U

static int open_segment(struct fs_file_t *wav, uint32_t seg, char *path,
			size_t path_len)
{
	int ret;

	snprintk(path, path_len, EMILY_DATA_DIR "/battery_%03u.wav", seg);
	fs_file_t_init(wav);
	ret = fs_open(wav, path, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret < 0) {
		return ret;
	}

	return emily_wav_begin(wav, EMILY_AUDIO_RATE_HZ,
			       EMILY_AUDIO_CHANNELS, EMILY_AUDIO_BITS);
}

int main(void)
{
	FATFS fat_fs;
	struct fs_mount_t mount;
	struct fs_file_t wav;
	struct fs_file_t status;
	struct emily_audio_context audio;
	struct emily_camera_context camera;
	int16_t samples[CHUNK_SAMPLES];
	char wav_path[96];
	uint32_t seg = 0U;
	uint32_t data_bytes = 0U;
	uint32_t crc = 0U;
	uint32_t photo_count = 0U;
	int64_t boot_ms;
	int64_t seg_start_ms;
	int64_t next_photo_ms;
	int64_t next_sync_ms;
	int ret;

	emily_banner("05 battery endurance");
	printk("ENDURANCE_SECONDS=%u (0 means run until battery depletion or manual reset)\n",
	       ENDURANCE_SECONDS);

	ret = emily_mount_sd(&fat_fs, &mount);
	emily_result("SD mount", ret);
	if (ret < 0) {
		return 0;
	}
	(void)emily_ensure_dir(EMILY_DATA_DIR);

	fs_file_t_init(&status);
	ret = fs_open(&status, EMILY_DATA_DIR "/battery_status.csv",
		      FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret < 0) {
		emily_result("open status", ret);
		return 0;
	}
	(void)emily_write_all(&status,
			      "uptime_ms,segment,audio_bytes,crc32,photos,audio_source,note\n",
			      63);

	ret = emily_audio_start(&audio, EMILY_AUDIO_RATE_HZ);
	emily_result("audio start", ret);
	if (ret < 0) {
		return 0;
	}

	ret = emily_camera_start(&camera);
	emily_result("camera start", ret);
	if (ret < 0) {
		printk("[WARN] endurance continues without camera\n");
	} else if (!camera.streaming) {
		printk("[INFO] camera sensor detected as %s; photo capture disabled\n",
		       emily_camera_format_name(&camera));
	}

	boot_ms = k_uptime_get();
	seg_start_ms = boot_ms;
	next_photo_ms = boot_ms + ((int64_t)PHOTO_INTERVAL_SECONDS * 1000LL);
	next_sync_ms = boot_ms + ((int64_t)SYNC_SECONDS * 1000LL);

	ret = open_segment(&wav, seg, wav_path, sizeof(wav_path));
	emily_result("open first segment", ret);
	if (ret < 0) {
		return 0;
	}

	while (ENDURANCE_SECONDS == 0U ||
	       (k_uptime_get() - boot_ms) < ((int64_t)ENDURANCE_SECONDS * 1000LL)) {
		size_t got = 0U;
		size_t bytes;
		int64_t now;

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
		now = k_uptime_get();

		if (camera.streaming && now >= next_photo_ms) {
			char raw_path[96];
			char meta_path[96];
			uint32_t photo_bytes = 0U;
			int photo_ret;

			snprintk(raw_path, sizeof(raw_path),
				 EMILY_DATA_DIR "/battery_photo_%04u.raw", photo_count);
			snprintk(meta_path, sizeof(meta_path),
				 EMILY_DATA_DIR "/battery_photo_%04u.txt", photo_count);
			photo_ret = emily_camera_capture_to_file(&camera, raw_path,
								 meta_path, &photo_bytes);
			printk("battery photo %u ret=%d bytes=%u\n",
			       photo_count, photo_ret, photo_bytes);
			photo_count++;
			next_photo_ms += ((int64_t)PHOTO_INTERVAL_SECONDS * 1000LL);
		}

		if (now >= next_sync_ms) {
			char line[160];
			int len;

			(void)emily_sync_file(&wav);
			len = snprintk(line, sizeof(line),
				       "%lld,%u,%u,%08x,%u,%s,sync\n",
				       now, seg, data_bytes, crc, photo_count,
				       emily_audio_source_name(&audio));
			(void)emily_write_all(&status, line, len);
			(void)emily_sync_file(&status);
			printk("battery sync uptime=%lld seg=%u bytes=%u photos=%u crc=%08x\n",
			       now, seg, data_bytes, photo_count, crc);
			next_sync_ms += ((int64_t)SYNC_SECONDS * 1000LL);
		}

		if ((now - seg_start_ms) >= ((int64_t)SEGMENT_SECONDS * 1000LL)) {
			(void)emily_wav_finish(&wav, EMILY_AUDIO_RATE_HZ,
					       EMILY_AUDIO_CHANNELS,
					       EMILY_AUDIO_BITS, data_bytes);
			fs_close(&wav);
			printk("battery segment %u closed path=%s bytes=%u crc=%08x\n",
			       seg, wav_path, data_bytes, crc);

			seg++;
			data_bytes = 0U;
			crc = 0U;
			seg_start_ms = now;
			ret = open_segment(&wav, seg, wav_path, sizeof(wav_path));
			if (ret < 0) {
				break;
			}
		}
	}

	(void)emily_wav_finish(&wav, EMILY_AUDIO_RATE_HZ,
			       EMILY_AUDIO_CHANNELS, EMILY_AUDIO_BITS, data_bytes);
	fs_close(&wav);
	(void)emily_sync_file(&status);
	fs_close(&status);
	(void)emily_camera_stop(&camera);
	(void)emily_audio_stop(&audio);
	(void)emily_unmount_sd(&mount);

	printk("05 complete ret=%d uptime_ms=%lld photos=%u\n",
	       ret, k_uptime_get() - boot_ms, photo_count);
	return 0;
}

/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "emily_audio.h"
#include "emily_sample_common.h"

#include <zephyr/drivers/gpio.h>
#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#define SESSION_SECONDS 1800U
#define SEGMENT_SECONDS 300U
#define CHUNK_SAMPLES 512U
#define SYNC_SECONDS 5U

static int setup_marker_button(void)
{
#if DT_NODE_HAS_STATUS(DT_ALIAS(sw0), okay)
	static const struct gpio_dt_spec sw = GPIO_DT_SPEC_GET(DT_ALIAS(sw0), gpios);

	if (!gpio_is_ready_dt(&sw)) {
		return -ENODEV;
	}

	return gpio_pin_configure_dt(&sw, GPIO_INPUT);
#else
	return -ENODEV;
#endif
}

static int read_marker_button(void)
{
#if DT_NODE_HAS_STATUS(DT_ALIAS(sw0), okay)
	static const struct gpio_dt_spec sw = GPIO_DT_SPEC_GET(DT_ALIAS(sw0), gpios);

	return gpio_pin_get_dt(&sw);
#else
	return 0;
#endif
}

static int open_wav_segment(struct fs_file_t *wav, uint32_t seg, char *path,
			    size_t path_len)
{
	int ret;

	snprintk(path, path_len, EMILY_DATA_DIR "/wear_%03u.wav", seg);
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
	struct fs_file_t session;
	struct fs_file_t markers;
	struct emily_audio_context audio;
	int16_t samples[CHUNK_SAMPLES];
	char wav_path[96];
	uint32_t seg = 0U;
	uint32_t marker_count = 0U;
	uint32_t data_bytes = 0U;
	uint32_t crc = 0U;
	bool was_pressed = false;
	int64_t start_ms;
	int64_t seg_start_ms;
	int64_t next_sync_ms;
	int ret;

	emily_banner("06 wear transcription quality");

	ret = emily_mount_sd(&fat_fs, &mount);
	emily_result("SD mount", ret);
	if (ret < 0) {
		return 0;
	}
	(void)emily_ensure_dir(EMILY_DATA_DIR);

	fs_file_t_init(&session);
	ret = fs_open(&session, EMILY_DATA_DIR "/wear_session.csv",
		      FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret < 0) {
		emily_result("open session", ret);
		return 0;
	}
	(void)emily_write_all(&session,
			      "event,segment,path,uptime_ms,bytes,crc32,audio_source\n",
			      58);

	fs_file_t_init(&markers);
	ret = fs_open(&markers, EMILY_DATA_DIR "/wear_markers.csv",
		      FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret < 0) {
		emily_result("open markers", ret);
		return 0;
	}
	(void)emily_write_all(&markers, "marker,uptime_ms,segment,byte_offset\n", 37);

	ret = setup_marker_button();
	if (ret == 0) {
		printk("marker button: press sw0 to annotate notable speech/noise moments\n");
	} else {
		printk("[WARN] marker button unavailable (%d); recording continues\n", ret);
	}

	ret = emily_audio_start(&audio, EMILY_AUDIO_RATE_HZ);
	emily_result("audio start", ret);
	if (ret < 0) {
		return 0;
	}

	start_ms = k_uptime_get();
	seg_start_ms = start_ms;
	next_sync_ms = start_ms + ((int64_t)SYNC_SECONDS * 1000LL);

	ret = open_wav_segment(&wav, seg, wav_path, sizeof(wav_path));
	emily_result("open first segment", ret);
	if (ret < 0) {
		return 0;
	}

	while ((k_uptime_get() - start_ms) < ((int64_t)SESSION_SECONDS * 1000LL)) {
		size_t got = 0U;
		size_t bytes;
		int64_t now;
		int pressed;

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

		pressed = read_marker_button();
		if (pressed > 0 && !was_pressed) {
			char line[96];
			int len;

			marker_count++;
			len = snprintk(line, sizeof(line), "%u,%lld,%u,%u\n",
				       marker_count, now, seg, data_bytes);
			(void)emily_write_all(&markers, line, len);
			(void)emily_sync_file(&markers);
			printk("marker %u at uptime=%lld segment=%u byte=%u\n",
			       marker_count, now, seg, data_bytes);
		}
		was_pressed = pressed > 0;

		if (now >= next_sync_ms) {
			(void)emily_sync_file(&wav);
			(void)emily_sync_file(&session);
			next_sync_ms += ((int64_t)SYNC_SECONDS * 1000LL);
		}

		if ((now - seg_start_ms) >= ((int64_t)SEGMENT_SECONDS * 1000LL)) {
			char line[192];
			int len;

			(void)emily_wav_finish(&wav, EMILY_AUDIO_RATE_HZ,
					       EMILY_AUDIO_CHANNELS,
					       EMILY_AUDIO_BITS, data_bytes);
			fs_close(&wav);

			len = snprintk(line, sizeof(line),
				       "segment_closed,%u,%s,%lld,%u,%08x,%s\n",
				       seg, wav_path, now, data_bytes, crc,
				       emily_audio_source_name(&audio));
			(void)emily_write_all(&session, line, len);
			(void)emily_sync_file(&session);
			printk("wear segment %u closed bytes=%u crc=%08x markers=%u\n",
			       seg, data_bytes, crc, marker_count);

			seg++;
			seg_start_ms = now;
			data_bytes = 0U;
			crc = 0U;
			ret = open_wav_segment(&wav, seg, wav_path, sizeof(wav_path));
			if (ret < 0) {
				break;
			}
		}
	}

	(void)emily_wav_finish(&wav, EMILY_AUDIO_RATE_HZ,
			       EMILY_AUDIO_CHANNELS, EMILY_AUDIO_BITS, data_bytes);
	fs_close(&wav);
	(void)emily_sync_file(&session);
	(void)emily_sync_file(&markers);
	fs_close(&session);
	fs_close(&markers);
	(void)emily_audio_stop(&audio);
	(void)emily_unmount_sd(&mount);

	printk("06 complete markers=%u source=%s\n",
	       marker_count, emily_audio_source_name(&audio));
	return 0;
}

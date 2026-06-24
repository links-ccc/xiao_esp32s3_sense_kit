/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "emily_audio.h"
#include "emily_camera.h"
#include "emily_sample_common.h"

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/buzzer.h>
#include <zephyr/drivers/display.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/rtc.h>
#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/storage/disk_access.h>
#include <zephyr/sys/printk.h>

static int check_display(void)
{
#if DT_HAS_CHOSEN(zephyr_display)
	const struct device *display = DEVICE_DT_GET(DT_CHOSEN(zephyr_display));
	uint8_t pixels[128];

	if (!device_is_ready(display)) {
		return -ENODEV;
	}

	for (size_t i = 0; i < sizeof(pixels); i++) {
		pixels[i] = (i & 1U) ? 0x55U : 0xaaU;
	}

	struct display_buffer_descriptor desc = {
		.buf_size = sizeof(pixels),
		.width = 128,
		.height = 8,
		.pitch = 128,
	};

	int ret = display_blanking_off(display);

	if (ret < 0) {
		return ret;
	}

	return display_write(display, 0, 0, &desc, pixels);
#else
	return -ENODEV;
#endif
}

static int check_button(void)
{
#if DT_NODE_HAS_STATUS(DT_ALIAS(sw0), okay)
	static const struct gpio_dt_spec sw = GPIO_DT_SPEC_GET(DT_ALIAS(sw0), gpios);
	int ret;

	if (!gpio_is_ready_dt(&sw)) {
		return -ENODEV;
	}

	ret = gpio_pin_configure_dt(&sw, GPIO_INPUT);
	if (ret < 0) {
		return ret;
	}

	ret = gpio_pin_get_dt(&sw);
	if (ret >= 0) {
		emily_host_printf("button sw0 current state=%d\n", ret);
		ret = 0;
	}

	return ret;
#else
	return -ENODEV;
#endif
}

static int check_buzzer(void)
{
#if DT_NODE_HAS_STATUS(DT_ALIAS(buzzer0), okay)
	const struct device *buzzer = DEVICE_DT_GET(DT_ALIAS(buzzer0));

	if (!device_is_ready(buzzer)) {
		return -ENODEV;
	}

	int ret = buzzer_beep(buzzer, 120);

	k_sleep(K_MSEC(160));
	(void)buzzer_stop(buzzer);
	return ret;
#else
	emily_host_printf("[SKIP] buzzer0 alias is not present in devicetree\n");
	return 0;
#endif
}

static int check_rtc(void)
{
#if DT_HAS_CHOSEN(zephyr_rtc)
	const struct device *rtc = DEVICE_DT_GET(DT_CHOSEN(zephyr_rtc));
	struct rtc_time tm = {0};
	int ret;

	if (!device_is_ready(rtc)) {
		return -ENODEV;
	}

	ret = rtc_get_time(rtc, &tm);
	if (ret == -ENODATA) {
		struct rtc_time baseline = {
			.tm_sec = 0,
			.tm_min = 0,
			.tm_hour = 0,
			.tm_mday = 1,
			.tm_mon = 0,
			.tm_year = 126,
			.tm_wday = 4,
			.tm_yday = 0,
			.tm_isdst = -1,
			.tm_nsec = 0,
		};

		emily_host_printf("rtc time unset; initializing validation baseline\n");
		ret = rtc_set_time(rtc, &baseline);
		if (ret < 0) {
			return ret;
		}
		ret = rtc_get_time(rtc, &tm);
	}
	if (ret == 0) {
		emily_host_printf("rtc time: %04d-%02d-%02d %02d:%02d:%02d\n",
				  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
				  tm.tm_hour, tm.tm_min, tm.tm_sec);
	}

	return ret;
#else
	return -ENODEV;
#endif
}

static int check_sd(bool *mounted_out, FATFS *fat_fs, struct fs_mount_t *mount)
{
	struct fs_file_t file;
	const char probe[] = "emily sd probe\n";
	uint32_t sector_count = 0U;
	uint32_t sector_size = 0U;
	int ret;

	*mounted_out = false;

	ret = disk_access_init("SD");
	emily_host_printf("sd disk_access_init(\"SD\")=%d\n", ret);
	emily_host_printf("sd disk_access_status(\"SD\")=%d\n", disk_access_status("SD"));
	if (ret == 0) {
		int count_ret = disk_access_ioctl("SD", DISK_IOCTL_GET_SECTOR_COUNT, &sector_count);
		int size_ret = disk_access_ioctl("SD", DISK_IOCTL_GET_SECTOR_SIZE, &sector_size);

		emily_host_printf("sd sector_count ret=%d value=%u\n", count_ret, sector_count);
		emily_host_printf("sd sector_size ret=%d value=%u\n", size_ret, sector_size);
	}

	ret = emily_mount_sd(fat_fs, mount);
	if (ret < 0) {
		return ret;
	}
	*mounted_out = true;

	ret = emily_ensure_dir(EMILY_DATA_DIR);
	if (ret < 0) {
		return ret;
	}

	fs_file_t_init(&file);
	ret = fs_open(&file, EMILY_DATA_DIR "/init_probe.txt",
		      FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret < 0) {
		return ret;
	}

	ret = emily_write_all(&file, probe, sizeof(probe) - 1U);
	if (ret == 0) {
		ret = emily_sync_file(&file);
	}
	fs_close(&file);

	return ret;
}

static void record_result(const char *name, int ret, bool *failed)
{
	emily_result(name, ret);
	if (ret < 0) {
		*failed = true;
	}
}

int main(void)
{
	FATFS fat_fs;
	struct fs_mount_t mount;
	bool sd_mounted = false;
	bool failed = false;
	struct emily_audio_context audio;
	struct emily_camera_context camera;
	uint32_t photo_bytes = 0U;
	int ret;

	emily_banner("01 all peripherals init");

	ret = check_display();
	record_result("OLED display", ret, &failed);

	ret = check_button();
	record_result("button sw0", ret, &failed);

	ret = check_buzzer();
	record_result("buzzer0 alias", ret, &failed);

	ret = check_rtc();
	record_result("RTC", ret, &failed);

	ret = check_sd(&sd_mounted, &fat_fs, &mount);
	record_result("SD mount/write", ret, &failed);

	ret = emily_audio_start(&audio, EMILY_AUDIO_RATE_HZ);
	record_result("audio subsystem", ret, &failed);
	if (!emily_audio_using_real_input(&audio)) {
		emily_host_printf("[WARN] microphone is not real input; using %s source\n",
				  emily_audio_source_name(&audio));
	}
	(void)emily_audio_stop(&audio);

	ret = emily_camera_start(&camera);
	record_result("camera start", ret, &failed);
	if (ret == 0 && sd_mounted && camera.streaming) {
		ret = emily_camera_capture_to_file(&camera,
						   EMILY_DATA_DIR "/init_camera.raw",
						   EMILY_DATA_DIR "/init_camera.txt",
						   &photo_bytes);
		emily_host_printf("camera probe bytes=%u\n", photo_bytes);
		record_result("camera capture to SD", ret, &failed);
	} else if (ret == 0 && !camera.streaming) {
		emily_host_printf("camera capture skipped: %s has no video stream driver\n",
				  emily_camera_format_name(&camera));
	}
	(void)emily_camera_stop(&camera);

	if (sd_mounted) {
		(void)emily_unmount_sd(&mount);
	}

	emily_host_printf("01 complete\n");
	emily_host_printf("VALIDATION_RESULT=%s\n", failed ? "FAIL" : "PASS");
	return 0;
}

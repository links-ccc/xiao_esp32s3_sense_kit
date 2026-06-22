/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "emily_sample_common.h"

#include <errno.h>
#include <stdarg.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/printk.h>

#if defined(CONFIG_SOC_SERIES_ESP32S3)
#include <hal/usb_serial_jtag_ll.h>
#endif

#ifndef EMILY_STARTUP_DELAY_MS
#define EMILY_STARTUP_DELAY_MS 2000
#endif

#define EMILY_USJ_POLL_OUT_TIMEOUT_MS 50

#if defined(CONFIG_SOC_SERIES_ESP32S3)
static void emily_usb_serial_jtag_putc(uint8_t c)
{
	int64_t start_ms = k_uptime_get();

	do {
		if (usb_serial_jtag_ll_txfifo_writable()) {
			(void)usb_serial_jtag_ll_write_txfifo(&c, 1);
			usb_serial_jtag_ll_txfifo_flush();
			return;
		}
	} while ((k_uptime_get() - start_ms) < EMILY_USJ_POLL_OUT_TIMEOUT_MS);
}
#endif

static void emily_host_write(const char *line)
{
#if defined(CONFIG_SOC_SERIES_ESP32S3)
	usb_serial_jtag_ll_enable_bus_clock(true);
	usb_serial_jtag_ll_phy_enable_pad(true);
	for (const char *p = line; *p != '\0'; p++) {
		if (*p == '\n') {
			emily_usb_serial_jtag_putc('\r');
		}
		emily_usb_serial_jtag_putc((uint8_t)*p);
	}
#else
	printk("%s", line);
#endif
}

void emily_host_printf(const char *fmt, ...)
{
	char line[256];
	va_list args;
	int len;

	va_start(args, fmt);
	len = vsnprintk(line, sizeof(line), fmt, args);
	va_end(args);

	if (len < 0) {
		return;
	}

	line[sizeof(line) - 1U] = '\0';
	emily_host_write(line);
}

void emily_banner(const char *sample_name)
{
	k_sleep(K_MSEC(EMILY_STARTUP_DELAY_MS));
	emily_host_printf("\n=== Emily validation: %s ===\n", sample_name);
	emily_host_printf("Build target: XIAO ESP32S3 Sense + expansion shield\n");
}

void emily_result(const char *name, int ret)
{
	emily_host_printf("[%s] %s (%d)\n", ret == 0 ? "PASS" : "FAIL", name, ret);
}

int emily_mount_sd(FATFS *fat_fs, struct fs_mount_t *mount)
{
#if defined(CONFIG_FAT_FILESYSTEM_ELM)
	memset(fat_fs, 0, sizeof(*fat_fs));
	memset(mount, 0, sizeof(*mount));

	mount->type = FS_FATFS;
	mount->fs_data = fat_fs;
	mount->mnt_point = EMILY_SD_MOUNT;

	int ret = fs_mount(mount);

	if (ret == -EALREADY) {
		return 0;
	}

	return ret;
#else
	ARG_UNUSED(fat_fs);
	ARG_UNUSED(mount);
	return -ENOTSUP;
#endif
}

int emily_unmount_sd(struct fs_mount_t *mount)
{
	return fs_unmount(mount);
}

int emily_ensure_dir(const char *path)
{
	int ret = fs_mkdir(path);

	if (ret == -EEXIST) {
		return 0;
	}

	return ret;
}

int emily_write_all(struct fs_file_t *file, const void *data, size_t len)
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

int emily_sync_file(struct fs_file_t *file)
{
	return fs_sync(file);
}

void emily_fill_pattern(uint8_t *buf, size_t len, uint32_t seed)
{
	uint32_t x = seed ? seed : 0x31415926U;

	for (size_t i = 0; i < len; i++) {
		x = (1103515245U * x) + 12345U;
		buf[i] = (uint8_t)(x >> 16);
	}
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
	const uint32_t byte_rate = sample_rate * channels * (bits_per_sample / 8U);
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

	return emily_write_all(file, hdr, sizeof(hdr));
}

int emily_wav_begin(struct fs_file_t *file, uint32_t sample_rate,
		    uint16_t channels, uint16_t bits_per_sample)
{
	return emily_wav_write_header(file, sample_rate, channels, bits_per_sample, 0);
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

	return emily_sync_file(file);
}

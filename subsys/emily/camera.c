/*
 * Copyright (c) 2026
 * SPDX-License-Identifier: Apache-2.0
 */

#include <emily/camera.h>
#include <emily/storage.h>

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#if defined(CONFIG_VIDEO)
#include <zephyr/drivers/video.h>
#endif

LOG_MODULE_REGISTER(emily_camera, CONFIG_EMILY_KIT_LOG_LEVEL);

#ifndef CONFIG_VIDEO_BUFFER_POOL_NUM_MAX
#define CONFIG_VIDEO_BUFFER_POOL_NUM_MAX 3
#endif

#ifndef CONFIG_VIDEO_BUFFER_POOL_ALIGN
#define CONFIG_VIDEO_BUFFER_POOL_ALIGN 32
#endif

#define EMILY_CAMERA_WIDTH CONFIG_EMILY_CAMERA_WIDTH
#define EMILY_CAMERA_HEIGHT CONFIG_EMILY_CAMERA_HEIGHT
#define EMILY_CAMERA_FORMAT \
	(IS_ENABLED(CONFIG_EMILY_CAMERA_JPEG) ? VIDEO_PIX_FMT_JPEG : VIDEO_PIX_FMT_RGB565)
#define EMILY_CAMERA_DEQUEUE_TIMEOUT_MS \
	((CONFIG_EMILY_CAMERA_WIDTH >= 1024 || CONFIG_EMILY_CAMERA_HEIGHT >= 768) ? 20000 : 5000)
#define EMILY_OV3660_REG_PIDH 0x300aU
#define EMILY_OV3660_REG_PIDL 0x300bU
#define EMILY_OV3660_CHIP_ID 0x3660U
#define EMILY_OV3660_ALT_ADDR 0x3cU

#if defined(CONFIG_VIDEO) && DT_HAS_CHOSEN(zephyr_camera)
#define EMILY_HAS_CAMERA 1
#else
#define EMILY_HAS_CAMERA 0
#endif

#if DT_NODE_EXISTS(DT_NODELABEL(ov3660)) && DT_NODE_HAS_STATUS(DT_NODELABEL(ov3660), okay)
#define EMILY_HAS_OV3660_SENSOR 1
#else
#define EMILY_HAS_OV3660_SENSOR 0
#endif

#if EMILY_HAS_CAMERA
static uint32_t emily_camera_jpeg_payload_size(const uint8_t *data, uint32_t size)
{
	for (uint32_t i = 1U; i < size; i++) {
		if (data[i - 1U] == 0xffU && data[i] == 0xd9U) {
			return i + 1U;
		}
	}

	return size;
}

static uint32_t emily_camera_frame_bytes(const struct video_format *fmt,
					 const struct video_buffer *vbuf)
{
	uint32_t bytes = vbuf->bytesused ? vbuf->bytesused : vbuf->size;

	if (fmt->pixelformat == VIDEO_PIX_FMT_JPEG) {
		bytes = emily_camera_jpeg_payload_size(vbuf->buffer, bytes);
	}

	return bytes;
}

static int emily_camera_requeue_output_buffers(struct emily_camera_context *ctx)
{
	while (true) {
		struct video_buffer *vbuf = NULL;
		int ret = video_dequeue(ctx->dev, &vbuf, K_NO_WAIT);

		if (ret == -EAGAIN) {
			return 0;
		}
		if (ret < 0) {
			return ret;
		}
		if (vbuf == NULL) {
			return 0;
		}

		vbuf->type = VIDEO_BUF_TYPE_OUTPUT;
		ret = video_enqueue(ctx->dev, vbuf);
		if (ret < 0) {
			return ret;
		}
	}
}

static int emily_camera_restart_stream(struct emily_camera_context *ctx)
{
	int ret;

	if (ctx->streaming) {
		ret = video_stream_stop(ctx->dev, VIDEO_BUF_TYPE_OUTPUT);
		ctx->streaming = false;
		if (ret < 0) {
			return ret;
		}
	}

	ret = emily_camera_requeue_output_buffers(ctx);
	if (ret < 0) {
		return ret;
	}

	ret = video_stream_start(ctx->dev, VIDEO_BUF_TYPE_OUTPUT);
	ctx->streaming = ret == 0;
	return ret;
}
#endif

#if EMILY_HAS_OV3660_SENSOR
static int emily_ov3660_read_reg(const struct i2c_dt_spec *sensor, uint16_t reg,
				 uint8_t *value)
{
	uint8_t reg_addr[2] = {
		(uint8_t)(reg >> 8),
		(uint8_t)(reg & 0xffU),
	};

	return i2c_write_read_dt(sensor, reg_addr, sizeof(reg_addr), value, 1);
}

static int emily_ov3660_read_id_at(const struct i2c_dt_spec *base, uint16_t addr,
				   uint16_t *id)
{
	struct i2c_dt_spec sensor = *base;
	uint8_t high;
	uint8_t low;
	int ret;

	sensor.addr = addr;
	ret = emily_ov3660_read_reg(&sensor, EMILY_OV3660_REG_PIDH, &high);
	if (ret < 0) {
		return ret;
	}

	ret = emily_ov3660_read_reg(&sensor, EMILY_OV3660_REG_PIDL, &low);
	if (ret < 0) {
		return ret;
	}

	*id = ((uint16_t)high << 8) | low;
	return 0;
}
#endif

static int emily_camera_probe_sensor(struct emily_camera_context *ctx)
{
#if EMILY_HAS_OV3660_SENSOR
	const struct i2c_dt_spec sensor = I2C_DT_SPEC_GET(DT_NODELABEL(ov3660));
	const uint16_t addrs[] = { sensor.addr, EMILY_OV3660_ALT_ADDR };
	int last_ret = -ENODEV;

	if (!i2c_is_ready_dt(&sensor)) {
		LOG_WRN("camera probe: I2C bus %s not ready", sensor.bus->name);
		return -ENODEV;
	}

	k_msleep(20);
	for (size_t i = 0; i < ARRAY_SIZE(addrs); i++) {
		uint16_t id;
		int ret;

		if (i > 0 && addrs[i] == addrs[0]) {
			continue;
		}

		ret = emily_ov3660_read_id_at(&sensor, addrs[i], &id);
		if (ret < 0) {
			LOG_WRN("camera probe addr=0x%02x failed (%d)", addrs[i], ret);
			last_ret = ret;
			continue;
		}

		LOG_INF("camera sensor: OV3660 addr=0x%02x id=0x%04x probe-only",
			addrs[i], id);
		if (id != EMILY_OV3660_CHIP_ID) {
			return -EIO;
		}

		ctx->sensor_ready = true;
		ctx->sensor_id = id;
		return 0;
	}

	return last_ret;
#else
	ARG_UNUSED(ctx);
	return -ENODEV;
#endif
}

int emily_camera_start(struct emily_camera_context *ctx)
{
	if (ctx == NULL) {
		return -EINVAL;
	}

	memset(ctx, 0, sizeof(*ctx));

#if EMILY_HAS_CAMERA
	ctx->dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_camera));
	if (!device_is_ready(ctx->dev)) {
		return -ENODEV;
	}

	struct video_caps caps = {
		.type = VIDEO_BUF_TYPE_OUTPUT,
	};
	int ret = video_get_caps(ctx->dev, &caps);

	if (ret < 0) {
		return ret;
	}

	ctx->fmt.type = VIDEO_BUF_TYPE_OUTPUT;
	ret = video_get_format(ctx->dev, &ctx->fmt);
	if (ret < 0) {
		return ret;
	}

	ctx->fmt.width = EMILY_CAMERA_WIDTH;
	ctx->fmt.height = EMILY_CAMERA_HEIGHT;
	ctx->fmt.pixelformat = EMILY_CAMERA_FORMAT;

	ret = video_set_compose_format(ctx->dev, &ctx->fmt);
	if (ret < 0) {
		return ret;
	}

	uint8_t requested = (uint8_t)CONFIG_EMILY_CAMERA_BUFFER_COUNT;
	uint8_t needed = requested ? MAX(requested, caps.min_vbuf_count) :
				     MAX(caps.min_vbuf_count, 2U);
	uint8_t available = MIN((uint8_t)CONFIG_VIDEO_BUFFER_POOL_NUM_MAX, needed);

	if (needed > CONFIG_VIDEO_BUFFER_POOL_NUM_MAX || available == 0U) {
		return -ENOMEM;
	}

	for (uint8_t i = 0; i < available; i++) {
		struct video_buffer *vbuf;

		vbuf = video_buffer_aligned_alloc(
			ctx->fmt.size, CONFIG_VIDEO_BUFFER_POOL_ALIGN, K_NO_WAIT);
		if (vbuf == NULL) {
			return -ENOMEM;
		}

		vbuf->type = VIDEO_BUF_TYPE_OUTPUT;
		ret = video_enqueue(ctx->dev, vbuf);
		if (ret < 0) {
			return ret;
		}

		ctx->queued_buffers++;
	}

	ret = video_stream_start(ctx->dev, VIDEO_BUF_TYPE_OUTPUT);
	if (ret < 0) {
		return ret;
	}

	ctx->streaming = true;
	LOG_INF("camera source: %s %ux%u size=%u",
		VIDEO_FOURCC_TO_STR(ctx->fmt.pixelformat), ctx->fmt.width,
		ctx->fmt.height, ctx->fmt.size);
	return 0;
#else
	return emily_camera_probe_sensor(ctx);
#endif
}

int emily_camera_capture_to_file(struct emily_camera_context *ctx,
				 const char *raw_path, const char *meta_path,
				 uint32_t *bytes_written)
{
	if (bytes_written != NULL) {
		*bytes_written = 0U;
	}

	if (ctx == NULL || raw_path == NULL) {
		return -EINVAL;
	}

#if EMILY_HAS_CAMERA
	struct video_buffer *vbuf = NULL;
	int ret;

	if (!ctx->streaming) {
		ret = emily_camera_restart_stream(ctx);
		if (ret < 0) {
			return ret;
		}
	}

	ret = video_dequeue(ctx->dev, &vbuf, K_MSEC(EMILY_CAMERA_DEQUEUE_TIMEOUT_MS));

	if (ret < 0) {
		if (ret == -EAGAIN) {
			int restart_ret = emily_camera_restart_stream(ctx);

			if (restart_ret < 0) {
				return restart_ret;
			}

			ret = video_dequeue(ctx->dev, &vbuf,
					    K_MSEC(EMILY_CAMERA_DEQUEUE_TIMEOUT_MS));
		}
	}
	if (ret < 0) {
		return ret;
	}

	ret = video_stream_stop(ctx->dev, VIDEO_BUF_TYPE_OUTPUT);
	ctx->streaming = false;
	if (ret < 0) {
		vbuf->type = VIDEO_BUF_TYPE_OUTPUT;
		(void)video_enqueue(ctx->dev, vbuf);
		return ret;
	}

	struct fs_file_t raw;

	fs_file_t_init(&raw);
	ret = fs_open(&raw, raw_path, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret == 0) {
		uint32_t bytes = emily_camera_frame_bytes(&ctx->fmt, vbuf);

		ret = emily_storage_write_all(&raw, vbuf->buffer, bytes);
		if (ret == 0) {
			ret = emily_storage_sync_file(&raw);
		}
		fs_close(&raw);

		if (ret == 0 && bytes_written != NULL) {
			*bytes_written = bytes;
		}
	}

	if (ret == 0 && meta_path != NULL) {
		char meta[192];
		struct fs_file_t mf;
		int len;
		int mret;

		len = snprintk(
			meta, sizeof(meta),
			"fourcc=%s\nwidth=%u\nheight=%u\npitch=%u\n"
			"size=%u\nbytesused=%u\ntimestamp_ms=%u\n",
			VIDEO_FOURCC_TO_STR(ctx->fmt.pixelformat), ctx->fmt.width,
			ctx->fmt.height, ctx->fmt.pitch, ctx->fmt.size,
			vbuf->bytesused, vbuf->timestamp);
		if (len < 0 || (size_t)len >= sizeof(meta)) {
			ret = -ENAMETOOLONG;
		} else {
			fs_file_t_init(&mf);
			mret = fs_open(&mf, meta_path,
				       FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
			if (mret == 0) {
				mret = emily_storage_write_all(&mf, meta,
							       (size_t)len);
				if (mret == 0) {
					mret = emily_storage_sync_file(&mf);
				}
				fs_close(&mf);
			}
			if (mret < 0) {
				ret = mret;
			}
		}
	}

	vbuf->type = VIDEO_BUF_TYPE_OUTPUT;
	int qret = video_enqueue(ctx->dev, vbuf);

	if (qret == 0) {
		qret = emily_camera_requeue_output_buffers(ctx);
	}
	if (qret == 0) {
		qret = video_stream_start(ctx->dev, VIDEO_BUF_TYPE_OUTPUT);
		ctx->streaming = qret == 0;
	}

	return ret < 0 ? ret : qret;
#else
	ARG_UNUSED(meta_path);
	return -ENOTSUP;
	#endif
}

int emily_camera_wait_async(struct emily_camera_context *ctx)
{
	ARG_UNUSED(ctx);
	return 0;
}

int emily_camera_stop(struct emily_camera_context *ctx)
{
	if (ctx == NULL) {
		return 0;
	}

#if EMILY_HAS_CAMERA
	if (ctx->streaming) {
		ctx->streaming = false;
		return video_stream_stop(ctx->dev, VIDEO_BUF_TYPE_OUTPUT);
	}
#endif

	return 0;
}

const char *emily_camera_format_name(const struct emily_camera_context *ctx)
{
#if EMILY_HAS_CAMERA
	static char fourcc[5];

	if (ctx == NULL || !ctx->streaming) {
		return "stopped";
	}

	fourcc[0] = (char)(ctx->fmt.pixelformat & 0xffU);
	fourcc[1] = (char)((ctx->fmt.pixelformat >> 8) & 0xffU);
	fourcc[2] = (char)((ctx->fmt.pixelformat >> 16) & 0xffU);
	fourcc[3] = (char)((ctx->fmt.pixelformat >> 24) & 0xffU);
	fourcc[4] = '\0';

	return fourcc;
#else
	if (ctx != NULL && ctx->sensor_ready) {
		return "ov3660-probe";
	}
	return "unavailable";
#endif
}

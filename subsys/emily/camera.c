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

#define EMILY_CAMERA_WIDTH 240U
#define EMILY_CAMERA_HEIGHT 240U
#define EMILY_CAMERA_FORMAT VIDEO_FOURCC_FROM_STR("RGBP")

#if defined(CONFIG_VIDEO) && DT_HAS_CHOSEN(zephyr_camera)
#define EMILY_HAS_CAMERA 1
#else
#define EMILY_HAS_CAMERA 0
#endif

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

	uint8_t needed = MAX(caps.min_vbuf_count, 2U);
	uint8_t available = MIN((uint8_t)CONFIG_VIDEO_BUFFER_POOL_NUM_MAX,
				(uint8_t)3U);

	if (needed > available) {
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
	return -ENODEV;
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
	if (!ctx->streaming) {
		return -EIO;
	}

	struct video_buffer *vbuf = NULL;
	int ret = video_dequeue(ctx->dev, &vbuf, K_SECONDS(5));

	if (ret < 0) {
		return ret;
	}

	struct fs_file_t raw;

	fs_file_t_init(&raw);
	ret = fs_open(&raw, raw_path, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret == 0) {
		uint32_t bytes = vbuf->bytesused ? vbuf->bytesused : vbuf->size;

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

	int qret = video_enqueue(ctx->dev, vbuf);

	return ret < 0 ? ret : qret;
#else
	ARG_UNUSED(meta_path);
	return -ENODEV;
#endif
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
	ARG_UNUSED(ctx);
	return "unavailable";
#endif
}

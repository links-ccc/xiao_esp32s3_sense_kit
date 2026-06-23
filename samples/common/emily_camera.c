/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "emily_camera.h"
#include "emily_sample_common.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#if defined(CONFIG_VIDEO)
#include <zephyr/drivers/video.h>
#endif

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
#define EMILY_CAMERA_PATH_MAX 96U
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

#if EMILY_HAS_OV3660_SENSOR && !EMILY_HAS_CAMERA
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

#if !EMILY_HAS_CAMERA
static int emily_camera_probe_sensor(struct emily_camera_context *ctx)
{
#if EMILY_HAS_OV3660_SENSOR && !EMILY_HAS_CAMERA
	const struct i2c_dt_spec sensor = I2C_DT_SPEC_GET(DT_NODELABEL(ov3660));
	const uint16_t addrs[] = { sensor.addr, EMILY_OV3660_ALT_ADDR };
	int last_ret = -ENODEV;

	if (!i2c_is_ready_dt(&sensor)) {
		emily_host_printf("camera probe: I2C bus %s not ready\n",
				  sensor.bus->name);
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
			emily_host_printf("camera probe addr=0x%02x failed (%d)\n",
					  addrs[i], ret);
			last_ret = ret;
			continue;
		}

		emily_host_printf(
			"camera sensor: OV3660 addr=0x%02x id=0x%04x probe-only\n",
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
#endif /* !EMILY_HAS_CAMERA */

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

static int emily_camera_write_all_chunked(struct fs_file_t *file,
					  const void *data, size_t len)
{
	return emily_write_all(file, data, len);
}

static int emily_camera_write_frame_file(const struct video_format *fmt,
					 const struct video_buffer *vbuf,
					 const char *raw_path,
					 const char *meta_path,
					 uint32_t stored_bytes)
{
	struct fs_file_t raw;
	int ret;

	fs_file_t_init(&raw);
	ret = emily_open_file(&raw, raw_path, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret < 0) {
		return ret;
	}

	ret = emily_camera_write_all_chunked(&raw, vbuf->buffer, stored_bytes);
	if (ret == 0) {
		ret = emily_sync_file(&raw);
	}
	(void)emily_close_file(&raw);
	if (ret < 0) {
		return ret;
	}

	if (meta_path != NULL) {
		char meta[224];
		struct fs_file_t mf;
		int len;
		int mret;

		len = snprintk(meta, sizeof(meta),
			       "fourcc=%s\nwidth=%u\nheight=%u\npitch=%u\n"
			       "size=%u\nbytesused=%u\nstored_bytes=%u\n"
			       "timestamp_ms=%u\n",
			       VIDEO_FOURCC_TO_STR(fmt->pixelformat), fmt->width,
			       fmt->height, fmt->pitch, fmt->size, vbuf->bytesused,
			       stored_bytes, vbuf->timestamp);
		if (len < 0 || (size_t)len >= sizeof(meta)) {
			return -ENAMETOOLONG;
		}

		fs_file_t_init(&mf);
		mret = emily_open_file(&mf, meta_path,
				       FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
		if (mret < 0) {
			return mret;
		}

		mret = emily_camera_write_all_chunked(&mf, meta, (size_t)len);
		if (mret == 0) {
			mret = emily_sync_file(&mf);
		}
		(void)emily_close_file(&mf);
		if (mret < 0) {
			return mret;
		}
	}

	return 0;
}

static int emily_camera_requeue_frame(struct emily_camera_context *ctx,
				      struct video_buffer *vbuf)
{
	int ret = video_enqueue(ctx->dev, vbuf);

	if (ret == 0 && ctx->queued_buffers == 1U) {
		ret = video_stream_start(ctx->dev, VIDEO_BUF_TYPE_OUTPUT);
		ctx->streaming = (ret == 0);
	}

	return ret;
}

#if IS_ENABLED(CONFIG_EMILY_CAMERA_ASYNC_WRITE)
struct emily_camera_async_job {
	struct emily_camera_context *ctx;
	struct video_buffer *vbuf;
	struct video_format fmt;
	char raw_path[EMILY_CAMERA_PATH_MAX];
	char meta_path[EMILY_CAMERA_PATH_MAX];
	uint32_t stored_bytes;
	bool has_meta;
};

K_MSGQ_DEFINE(emily_camera_async_msgq, sizeof(struct emily_camera_async_job), 1, 4);
K_SEM_DEFINE(emily_camera_async_idle, 1, 1);
K_THREAD_STACK_DEFINE(emily_camera_async_stack,
		      CONFIG_EMILY_CAMERA_ASYNC_WRITE_STACK_SIZE);

static struct k_thread emily_camera_async_thread;
static bool emily_camera_async_started;
static int emily_camera_async_ret;

static void emily_camera_async_thread_fn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	while (true) {
		struct emily_camera_async_job job;
		int ret;
		int qret;

		(void)k_msgq_get(&emily_camera_async_msgq, &job, K_FOREVER);

		ret = emily_camera_write_frame_file(
			&job.fmt, job.vbuf, job.raw_path,
			job.has_meta ? job.meta_path : NULL, job.stored_bytes);
		qret = emily_camera_requeue_frame(job.ctx, job.vbuf);
		emily_camera_async_ret = ret < 0 ? ret : qret;
		k_sem_give(&emily_camera_async_idle);
	}
}

static void emily_camera_async_ensure_started(void)
{
	if (emily_camera_async_started) {
		return;
	}

	k_thread_create(&emily_camera_async_thread, emily_camera_async_stack,
			K_THREAD_STACK_SIZEOF(emily_camera_async_stack),
			emily_camera_async_thread_fn, NULL, NULL, NULL,
			K_PRIO_PREEMPT(12), 0, K_NO_WAIT);
	emily_camera_async_started = true;
}

static int emily_camera_submit_async(struct emily_camera_context *ctx,
				     struct video_buffer *vbuf,
				     const char *raw_path,
				     const char *meta_path,
				     uint32_t stored_bytes)
{
	struct emily_camera_async_job job;
	int ret;

	emily_camera_async_ensure_started();

	ret = k_sem_take(&emily_camera_async_idle, K_NO_WAIT);
	if (ret < 0) {
		return ret;
	}
	if (emily_camera_async_ret < 0) {
		ret = emily_camera_async_ret;
		k_sem_give(&emily_camera_async_idle);
		return ret;
	}

	memset(&job, 0, sizeof(job));
	job.ctx = ctx;
	job.vbuf = vbuf;
	job.fmt = ctx->fmt;
	job.stored_bytes = stored_bytes;
	job.has_meta = meta_path != NULL;

	ret = snprintk(job.raw_path, sizeof(job.raw_path), "%s", raw_path);
	if (ret < 0 || (size_t)ret >= sizeof(job.raw_path)) {
		k_sem_give(&emily_camera_async_idle);
		return -ENAMETOOLONG;
	}

	if (meta_path != NULL) {
		ret = snprintk(job.meta_path, sizeof(job.meta_path), "%s", meta_path);
		if (ret < 0 || (size_t)ret >= sizeof(job.meta_path)) {
			k_sem_give(&emily_camera_async_idle);
			return -ENAMETOOLONG;
		}
	}

	ret = k_msgq_put(&emily_camera_async_msgq, &job, K_NO_WAIT);
	if (ret < 0) {
		k_sem_give(&emily_camera_async_idle);
	}

	return ret;
}
#endif /* CONFIG_EMILY_CAMERA_ASYNC_WRITE */
#endif /* EMILY_HAS_CAMERA */

int emily_camera_start(struct emily_camera_context *ctx)
{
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
	uint8_t needed = requested ? requested : MAX(caps.min_vbuf_count, 2U);
	uint8_t available = MIN((uint8_t)CONFIG_VIDEO_BUFFER_POOL_NUM_MAX, needed);

	if (needed > CONFIG_VIDEO_BUFFER_POOL_NUM_MAX || available == 0U) {
		return -ENOMEM;
	}

	for (uint8_t i = 0; i < available; i++) {
		struct video_buffer *vbuf = video_buffer_aligned_alloc(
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
	emily_host_printf("camera source: %s %ux%u size=%u\n",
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

#if EMILY_HAS_CAMERA
	if (!ctx->streaming) {
		return -EIO;
	}

	struct video_buffer *vbuf = NULL;
	int ret = video_dequeue(ctx->dev, &vbuf, K_MSEC(EMILY_CAMERA_DEQUEUE_TIMEOUT_MS));

	if (ret < 0) {
		return ret;
	}

	if (ctx->queued_buffers == 1U) {
		(void)video_stream_stop(ctx->dev, VIDEO_BUF_TYPE_OUTPUT);
		ctx->streaming = false;
	}

	uint32_t bytes = emily_camera_frame_bytes(&ctx->fmt, vbuf);

	if (bytes_written != NULL) {
		*bytes_written = bytes;
	}

#if IS_ENABLED(CONFIG_EMILY_CAMERA_ASYNC_WRITE)
	ret = emily_camera_submit_async(ctx, vbuf, raw_path, meta_path, bytes);
	if (ret == 0) {
		return 0;
	}
#else
	ret = emily_camera_write_frame_file(&ctx->fmt, vbuf, raw_path, meta_path,
					    bytes);
#endif

	int qret = emily_camera_requeue_frame(ctx, vbuf);

	return ret < 0 ? ret : qret;
#else
	ARG_UNUSED(ctx);
	ARG_UNUSED(raw_path);
	ARG_UNUSED(meta_path);
	return -ENOTSUP;
	#endif
}

int emily_camera_wait_async(struct emily_camera_context *ctx)
{
	ARG_UNUSED(ctx);

#if EMILY_HAS_CAMERA && IS_ENABLED(CONFIG_EMILY_CAMERA_ASYNC_WRITE)
	if (!emily_camera_async_started) {
		return 0;
	}

	(void)k_sem_take(&emily_camera_async_idle, K_FOREVER);
	int ret = emily_camera_async_ret;

	k_sem_give(&emily_camera_async_idle);
	return ret;
#else
	return 0;
#endif
}

int emily_camera_stop(struct emily_camera_context *ctx)
{
#if EMILY_HAS_CAMERA
	int ret = emily_camera_wait_async(ctx);

	if (ctx->streaming) {
		ctx->streaming = false;
		int sret = video_stream_stop(ctx->dev, VIDEO_BUF_TYPE_OUTPUT);

		return ret < 0 ? ret : sret;
	}

	return ret;
#else
	ARG_UNUSED(ctx);
#endif

	return 0;
}

const char *emily_camera_format_name(const struct emily_camera_context *ctx)
{
#if EMILY_HAS_CAMERA
	static char fourcc[5];

	if (!ctx->streaming) {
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

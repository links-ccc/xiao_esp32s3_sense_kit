/*
 * Copyright (c) 2026
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef EMILY_CAMERA_H_
#define EMILY_CAMERA_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/drivers/video.h>

struct emily_camera_context {
	const struct device *dev;
	struct video_format fmt;
	uint8_t queued_buffers;
	bool streaming;
	bool sensor_ready;
	uint16_t sensor_id;
};

int emily_camera_start(struct emily_camera_context *ctx);
int emily_camera_capture_to_file(struct emily_camera_context *ctx,
				 const char *raw_path, const char *meta_path,
				 uint32_t *bytes_written);
int emily_camera_wait_async(struct emily_camera_context *ctx);
int emily_camera_stop(struct emily_camera_context *ctx);

const char *emily_camera_format_name(const struct emily_camera_context *ctx);

#endif /* EMILY_CAMERA_H_ */

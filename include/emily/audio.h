/*
 * Copyright (c) 2026
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef EMILY_AUDIO_H_
#define EMILY_AUDIO_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct device;

#define EMILY_AUDIO_RATE_HZ 16000U
#define EMILY_AUDIO_BITS 16U
#define EMILY_AUDIO_CHANNELS 1U

struct emily_audio_context {
	const struct device *i2s_dev;
	bool using_i2s;
	bool using_pdm;
	uint32_t sample_rate;
	uint32_t sample_cursor;
	int64_t next_synthetic_deadline_ms;
};

int emily_audio_start(struct emily_audio_context *ctx, uint32_t sample_rate);
int emily_audio_read(struct emily_audio_context *ctx, int16_t *samples,
		     size_t sample_count, size_t *samples_read);
int emily_audio_stop(struct emily_audio_context *ctx);

const char *emily_audio_source_name(const struct emily_audio_context *ctx);
bool emily_audio_using_real_input(const struct emily_audio_context *ctx);

#endif /* EMILY_AUDIO_H_ */

/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "emily_audio.h"
#include "emily_sample_common.h"

#include <errno.h>
#include <math.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#if defined(CONFIG_I2S)
#include <zephyr/drivers/i2s.h>
#endif

#define EMILY_I2S_BLOCK_SIZE 2048U
#define EMILY_I2S_BLOCK_COUNT 8U

#if defined(CONFIG_I2S) && DT_NODE_HAS_STATUS(DT_NODELABEL(i2s0), okay)
#define EMILY_HAS_I2S0 1
K_MEM_SLAB_DEFINE(emily_i2s_rx_slab, EMILY_I2S_BLOCK_SIZE,
		  EMILY_I2S_BLOCK_COUNT, 32);
#else
#define EMILY_HAS_I2S0 0
#endif

static void fill_synthetic(struct emily_audio_context *ctx, int16_t *samples,
			   size_t sample_count)
{
	for (size_t i = 0; i < sample_count; i++) {
		uint32_t t = ctx->sample_cursor++;
		int32_t tri = (int32_t)((t % 160U) < 80U ? (t % 80U) : (80U - (t % 80U)));
		int32_t low = (int32_t)((t / 29U) & 0x3fU) - 32;

		samples[i] = (int16_t)((tri * 180) + (low * 24));
	}
}

int emily_audio_start(struct emily_audio_context *ctx, uint32_t sample_rate)
{
	memset(ctx, 0, sizeof(*ctx));
	ctx->sample_rate = sample_rate;
	ctx->next_synthetic_deadline_ms = k_uptime_get();

#if EMILY_HAS_I2S0
	ctx->i2s_dev = DEVICE_DT_GET(DT_NODELABEL(i2s0));
	if (device_is_ready(ctx->i2s_dev)) {
		struct i2s_config cfg = {
			.word_size = 16,
			.channels = 2,
			.format = I2S_FMT_DATA_FORMAT_I2S,
			.options = I2S_OPT_FRAME_CLK_CONTROLLER |
				   I2S_OPT_BIT_CLK_CONTROLLER,
			.frame_clk_freq = sample_rate,
			.mem_slab = &emily_i2s_rx_slab,
			.block_size = EMILY_I2S_BLOCK_SIZE,
			.timeout = 1000,
		};

		int ret = i2s_configure(ctx->i2s_dev, I2S_DIR_RX, &cfg);
		if (ret == 0) {
			ret = i2s_trigger(ctx->i2s_dev, I2S_DIR_RX, I2S_TRIGGER_START);
		}
		if (ret == 0) {
			ctx->using_i2s = true;
			emily_host_printf("audio source: i2s0 stereo RX, downmixed to mono\n");
			return 0;
		}

		emily_host_printf("audio i2s0 unavailable at runtime (%d), using synthetic PCM\n", ret);
	}
#endif

	emily_host_printf("audio source: synthetic PCM fallback\n");
	emily_host_printf("note: onboard XIAO ESP32S3 Sense PDM microphone needs a PDM-capable driver path\n");
	return 0;
}

int emily_audio_read(struct emily_audio_context *ctx, int16_t *samples,
		     size_t sample_count, size_t *samples_read)
{
	*samples_read = 0U;

#if EMILY_HAS_I2S0
	if (ctx->using_i2s) {
		void *block = NULL;
		size_t block_size = 0U;
		int ret = i2s_read(ctx->i2s_dev, &block, &block_size);

		if (ret < 0) {
			emily_host_printf("i2s_read failed (%d), switching to synthetic PCM\n", ret);
			ctx->using_i2s = false;
			ctx->next_synthetic_deadline_ms = k_uptime_get();
		} else {
			const int16_t *stereo = block;
			size_t frames = block_size / (sizeof(int16_t) * 2U);
			size_t n = MIN(sample_count, frames);

			for (size_t i = 0; i < n; i++) {
				samples[i] = stereo[i * 2U];
			}

			k_mem_slab_free(&emily_i2s_rx_slab, block);
			*samples_read = n;
			return 0;
		}
	}
#endif

	fill_synthetic(ctx, samples, sample_count);
	*samples_read = sample_count;

	int64_t duration_ms = ((int64_t)sample_count * 1000LL) / ctx->sample_rate;
	ctx->next_synthetic_deadline_ms += duration_ms;
	int64_t now = k_uptime_get();

	if (ctx->next_synthetic_deadline_ms > now) {
		k_sleep(K_MSEC(ctx->next_synthetic_deadline_ms - now));
	} else {
		ctx->next_synthetic_deadline_ms = now;
	}

	return 0;
}

int emily_audio_stop(struct emily_audio_context *ctx)
{
#if EMILY_HAS_I2S0
	if (ctx->using_i2s) {
		int ret = i2s_trigger(ctx->i2s_dev, I2S_DIR_RX, I2S_TRIGGER_STOP);
		ctx->using_i2s = false;
		return ret;
	}
#endif

	return 0;
}

const char *emily_audio_source_name(const struct emily_audio_context *ctx)
{
	return ctx->using_i2s ? "i2s" : "synthetic";
}

bool emily_audio_using_real_input(const struct emily_audio_context *ctx)
{
	return ctx->using_i2s;
}

/*
 * Copyright (c) 2026
 * SPDX-License-Identifier: Apache-2.0
 */

#include <emily/audio.h>

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#if defined(CONFIG_I2S)
#include <zephyr/drivers/i2s.h>
#endif

#if defined(CONFIG_SOC_SERIES_ESP32S3) && defined(CONFIG_I2S)
#include <esp_clk_tree.h>
#include <hal/i2s_hal.h>
#include <hal/i2s_types.h>
#endif

LOG_MODULE_REGISTER(emily_audio, CONFIG_EMILY_KIT_LOG_LEVEL);

#define EMILY_I2S_BLOCK_SIZE 1024U
#define EMILY_I2S_BLOCK_COUNT 8U

#if defined(CONFIG_I2S) && DT_NODE_HAS_STATUS(DT_NODELABEL(i2s0), okay)
#define EMILY_HAS_I2S0 1
K_MEM_SLAB_DEFINE(emily_i2s_rx_slab, EMILY_I2S_BLOCK_SIZE,
		  EMILY_I2S_BLOCK_COUNT, 32);
#else
#define EMILY_HAS_I2S0 0
#endif

#if EMILY_HAS_I2S0 && defined(CONFIG_SOC_SERIES_ESP32S3)
#define EMILY_HAS_ESP32S3_PDM 1
#else
#define EMILY_HAS_ESP32S3_PDM 0
#endif

static void fill_synthetic(struct emily_audio_context *ctx, int16_t *samples,
			   size_t sample_count)
{
	for (size_t i = 0; i < sample_count; i++) {
		uint32_t t = ctx->sample_cursor++;
		int32_t tri = (int32_t)((t % 160U) < 80U ? (t % 80U) :
							       (80U - (t % 80U)));
		int32_t low = (int32_t)((t / 29U) & 0x3fU) - 32;

		samples[i] = (int16_t)((tri * 180) + (low * 24));
	}
}

#if EMILY_HAS_ESP32S3_PDM
static int configure_esp32s3_pdm_rx(uint32_t sample_rate)
{
	i2s_hal_clock_info_t clk_info;
	i2s_hal_context_t hal;
	i2s_hal_slot_config_t slot_cfg = {
		.data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
		.slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
		.slot_mode = I2S_SLOT_MODE_MONO,
		.pdm_rx = {
			.slot_mask = I2S_PDM_SLOT_LEFT,
			.data_fmt = I2S_PDM_DATA_FMT_PCM,
		},
	};
	uint32_t sclk = 0U;
	uint32_t bclk;
	int ret;

	ret = esp_clk_tree_src_get_freq_hz(I2S_CLK_SRC_DEFAULT,
					   ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED,
					   &sclk);
	if (ret != 0 || sclk == 0U) {
		LOG_WRN("audio PDM clock source unavailable (%d)", ret);
		return -EIO;
	}

	bclk = sample_rate * I2S_LL_PDM_BCK_FACTOR * 2U;
	clk_info.bclk = bclk;
	clk_info.bclk_div = 8U;
	clk_info.mclk = bclk * clk_info.bclk_div;
	clk_info.sclk = sclk;
	clk_info.mclk_div = sclk / clk_info.mclk;
	if (clk_info.mclk_div == 0U) {
		return -EINVAL;
	}

	i2s_hal_init(&hal, 0);
	i2s_hal_pdm_set_rx_slot(&hal, false, &slot_cfg);
	i2s_ll_rx_set_pdm_dsr(hal.dev, I2S_PDM_DSR_16S);
	i2s_hal_set_rx_clock(&hal, &clk_info, I2S_CLK_SRC_DEFAULT, NULL);
	i2s_hal_pdm_enable_rx_channel(&hal, true);
	i2s_ll_rx_update(hal.dev);

	return 0;
}
#endif

int emily_audio_start(struct emily_audio_context *ctx, uint32_t sample_rate)
{
	if (ctx == NULL || sample_rate == 0U) {
		return -EINVAL;
	}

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
		int ret;

		ret = i2s_configure(ctx->i2s_dev, I2S_DIR_RX, &cfg);
#if EMILY_HAS_ESP32S3_PDM
		if (ret == 0) {
			ret = configure_esp32s3_pdm_rx(sample_rate);
		}
#endif
		if (ret == 0) {
			ret = i2s_trigger(ctx->i2s_dev, I2S_DIR_RX,
					  I2S_TRIGGER_START);
		}
		if (ret == 0) {
			ctx->using_i2s = true;
#if EMILY_HAS_ESP32S3_PDM
			ctx->using_pdm = true;
			LOG_INF("audio source: esp32s3 i2s0 PDM RX mono");
#else
			LOG_INF("audio source: i2s0 stereo RX, downmixed to mono");
#endif
			return 0;
		}

		LOG_WRN("audio i2s0 unavailable at runtime (%d)", ret);
	}
#endif

	LOG_WRN("audio source: synthetic PCM fallback");
	return 0;
}

int emily_audio_read(struct emily_audio_context *ctx, int16_t *samples,
		     size_t sample_count, size_t *samples_read)
{
	if (ctx == NULL || samples == NULL || samples_read == NULL) {
		return -EINVAL;
	}

	*samples_read = 0U;

#if EMILY_HAS_I2S0
	if (ctx->using_i2s) {
		void *block = NULL;
		size_t block_size = 0U;
		int ret = i2s_read(ctx->i2s_dev, &block, &block_size);

		if (ret < 0) {
			LOG_WRN("i2s_read failed (%d), switching to synthetic", ret);
			ctx->using_i2s = false;
			ctx->using_pdm = false;
			ctx->next_synthetic_deadline_ms = k_uptime_get();
		} else {
			const int16_t *pcm = block;
			size_t n = block_size / sizeof(int16_t);

			n = ctx->using_pdm ? MIN(sample_count, n) :
					     MIN(sample_count, n / 2U);

			for (size_t i = 0; i < n; i++) {
				samples[i] = ctx->using_pdm ? pcm[i] :
							   pcm[i * 2U];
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
	int64_t now;

	ctx->next_synthetic_deadline_ms += duration_ms;
	now = k_uptime_get();

	if (ctx->next_synthetic_deadline_ms > now) {
		k_sleep(K_MSEC(ctx->next_synthetic_deadline_ms - now));
	} else {
		ctx->next_synthetic_deadline_ms = now;
	}

	return 0;
}

int emily_audio_stop(struct emily_audio_context *ctx)
{
	if (ctx == NULL) {
		return -EINVAL;
	}

#if EMILY_HAS_I2S0
	if (ctx->using_i2s) {
		int ret = i2s_trigger(ctx->i2s_dev, I2S_DIR_RX,
				      I2S_TRIGGER_STOP);

		ctx->using_i2s = false;
		ctx->using_pdm = false;
		return ret;
	}
#endif

	return 0;
}

const char *emily_audio_source_name(const struct emily_audio_context *ctx)
{
	if (ctx != NULL && ctx->using_pdm) {
		return "pdm";
	}

	return ctx != NULL && ctx->using_i2s ? "i2s" : "synthetic";
}

bool emily_audio_using_real_input(const struct emily_audio_context *ctx)
{
	return ctx != NULL && ctx->using_i2s;
}

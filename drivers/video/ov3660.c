/*
 * OV3660 Zephyr video sensor driver for the Emily XIAO ESP32S3 Sense board.
 * Register programming is adapted from Espressif esp32-camera/OpenMV.
 *
 * SPDX-License-Identifier: MIT
 */

#define DT_DRV_COMPAT ovti_ov3660

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/video.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

LOG_MODULE_REGISTER(video_ov3660, CONFIG_VIDEO_LOG_LEVEL);

#define OV3660_REG_PIDH 0x300aU
#define OV3660_REG_PIDL 0x300bU
#define OV3660_CHIP_ID  0x3660U

typedef struct {
	uint16_t max_width;
	uint16_t max_height;
	uint16_t start_x;
	uint16_t start_y;
	uint16_t end_x;
	uint16_t end_y;
	uint16_t offset_x;
	uint16_t offset_y;
	uint16_t total_x;
	uint16_t total_y;
} ratio_settings_t;

#include "ov3660_regs.h"
#include "ov3660_settings.h"

enum ov3660_aspect_ratio {
	OV3660_RATIO_4X3,
	OV3660_RATIO_3X2,
	OV3660_RATIO_16X10,
	OV3660_RATIO_5X3,
	OV3660_RATIO_16X9,
	OV3660_RATIO_21X9,
	OV3660_RATIO_5X4,
	OV3660_RATIO_1X1,
	OV3660_RATIO_9X16,
};

struct ov3660_resolution {
	uint16_t width;
	uint16_t height;
	enum ov3660_aspect_ratio ratio;
};

static const struct ov3660_resolution ov3660_resolutions[] = {
	{96, 96, OV3660_RATIO_1X1},
	{160, 120, OV3660_RATIO_4X3},
	{128, 128, OV3660_RATIO_1X1},
	{176, 144, OV3660_RATIO_5X4},
	{240, 176, OV3660_RATIO_4X3},
	{240, 240, OV3660_RATIO_1X1},
	{320, 240, OV3660_RATIO_4X3},
	{320, 320, OV3660_RATIO_1X1},
	{400, 296, OV3660_RATIO_4X3},
	{480, 320, OV3660_RATIO_3X2},
	{640, 480, OV3660_RATIO_4X3},
	{800, 600, OV3660_RATIO_4X3},
	{1024, 768, OV3660_RATIO_4X3},
	{1280, 720, OV3660_RATIO_16X9},
	{1280, 1024, OV3660_RATIO_5X4},
	{1600, 1200, OV3660_RATIO_4X3},
	{1920, 1080, OV3660_RATIO_16X9},
	{720, 1280, OV3660_RATIO_9X16},
	{864, 1536, OV3660_RATIO_9X16},
	{2048, 1536, OV3660_RATIO_4X3},
};

struct ov3660_config {
	struct i2c_dt_spec i2c;
};

struct ov3660_data {
	struct video_format fmt;
	bool initialized;
};

static const struct video_format_cap ov3660_fmts[] = {
	{
		.pixelformat = VIDEO_PIX_FMT_RGB565,
		.width_min = 96,
		.width_max = 2048,
		.height_min = 96,
		.height_max = 1536,
		.width_step = 1,
		.height_step = 1,
	},
	{
		.pixelformat = VIDEO_PIX_FMT_JPEG,
		.width_min = 96,
		.width_max = 2048,
		.height_min = 96,
		.height_max = 1536,
		.width_step = 1,
		.height_step = 1,
	},
	{0},
};

static const struct ov3660_resolution *ov3660_find_resolution(uint32_t width,
							      uint32_t height)
{
	for (size_t i = 0; i < ARRAY_SIZE(ov3660_resolutions); i++) {
		if (ov3660_resolutions[i].width == width &&
		    ov3660_resolutions[i].height == height) {
			return &ov3660_resolutions[i];
		}
	}

	return NULL;
}

static int ov3660_write_reg(const struct i2c_dt_spec *i2c, uint16_t reg, uint8_t value)
{
	uint8_t data[3] = {
		(uint8_t)(reg >> 8),
		(uint8_t)(reg & 0xffU),
		value,
	};
	int ret = 0;

	for (uint8_t tries = MAX(CONFIG_VIDEO_I2C_RETRY_NUM + 1, 1); tries > 0; tries--) {
		ret = i2c_write_dt(i2c, data, sizeof(data));
		if (ret == 0) {
			return 0;
		}
		k_msleep(2);
	}

	LOG_ERR("write reg 0x%04x failed (%d)", reg, ret);
	return ret;
}

static int ov3660_read_reg(const struct i2c_dt_spec *i2c, uint16_t reg, uint8_t *value)
{
	uint8_t reg_addr[2] = {
		(uint8_t)(reg >> 8),
		(uint8_t)(reg & 0xffU),
	};
	int ret = 0;

	for (uint8_t tries = MAX(CONFIG_VIDEO_I2C_RETRY_NUM + 1, 1); tries > 0; tries--) {
		ret = i2c_write_read_dt(i2c, reg_addr, sizeof(reg_addr), value, 1);
		if (ret == 0) {
			return 0;
		}
		k_msleep(2);
	}

	LOG_ERR("read reg 0x%04x failed (%d)", reg, ret);
	return ret;
}

static int ov3660_write_reg16(const struct i2c_dt_spec *i2c, uint16_t reg,
				      uint16_t value)
{
	int ret;

	ret = ov3660_write_reg(i2c, reg, (uint8_t)(value >> 8));
	if (ret < 0) {
		return ret;
	}

	return ov3660_write_reg(i2c, reg + 1U, (uint8_t)(value & 0xffU));
}

static int ov3660_write_addr_reg(const struct i2c_dt_spec *i2c, uint16_t reg,
					 uint16_t x_value, uint16_t y_value)
{
	int ret;

	ret = ov3660_write_reg16(i2c, reg, x_value);
	if (ret < 0) {
		return ret;
	}

	return ov3660_write_reg16(i2c, reg + 2U, y_value);
}

static int ov3660_set_reg_bits(const struct i2c_dt_spec *i2c, uint16_t reg,
				       uint8_t mask, bool enable)
{
	uint8_t value;
	int ret;

	ret = ov3660_read_reg(i2c, reg, &value);
	if (ret < 0) {
		return ret;
	}

	if (enable) {
		value |= mask;
	} else {
		value &= ~mask;
	}

	return ov3660_write_reg(i2c, reg, value);
}

static int ov3660_write_regs(const struct i2c_dt_spec *i2c, const uint16_t regs[][2])
{
	for (size_t i = 0; regs[i][0] != REGLIST_TAIL; i++) {
		if (regs[i][0] == REG_DLY) {
			k_msleep(regs[i][1]);
			continue;
		}

		int ret = ov3660_write_reg(i2c, regs[i][0], (uint8_t)regs[i][1]);

		if (ret < 0) {
			return ret;
		}
	}

	return 0;
}

static int ov3660_set_ae_level(const struct i2c_dt_spec *i2c, int level)
{
	if (level < -5 || level > 5) {
		return -EINVAL;
	}

	int target = ((level + 5) * 10) + 5;
	int level_low = target * 23 / 25;
	int level_high = target * 27 / 25;
	int fast_low = level_low >> 1;
	int fast_high = MIN(level_high << 1, 255);
	int ret;

	ret = ov3660_write_reg(i2c, 0x3a0f, (uint8_t)level_high);
	ret |= ov3660_write_reg(i2c, 0x3a10, (uint8_t)level_low);
	ret |= ov3660_write_reg(i2c, 0x3a1b, (uint8_t)level_high);
	ret |= ov3660_write_reg(i2c, 0x3a1e, (uint8_t)level_low);
	ret |= ov3660_write_reg(i2c, 0x3a11, (uint8_t)fast_high);
	ret |= ov3660_write_reg(i2c, 0x3a1f, (uint8_t)fast_low);

	return ret < 0 ? ret : 0;
}

static int ov3660_set_pll(const struct i2c_dt_spec *i2c, bool bypass,
				  uint8_t multiplier, uint8_t sys_div, uint8_t pre_div,
				  bool root_2x, uint8_t seld5, bool pclk_manual,
				  uint8_t pclk_div)
{
	int ret;

	if (multiplier > 31 || sys_div > 15 || pre_div > 3 || pclk_div > 31 ||
	    seld5 > 3) {
		return -EINVAL;
	}

	ret = ov3660_write_reg(i2c, SC_PLLS_CTRL0, bypass ? 0x80 : 0x00);
	ret |= ov3660_write_reg(i2c, SC_PLLS_CTRL1, multiplier & 0x1f);
	ret |= ov3660_write_reg(i2c, SC_PLLS_CTRL2, 0x10 | (sys_div & 0x0f));
	ret |= ov3660_write_reg(i2c, SC_PLLS_CTRL3,
			       ((pre_div & 0x03) << 4) | seld5 |
			       (root_2x ? 0x40 : 0x00));
	ret |= ov3660_write_reg(i2c, PCLK_RATIO, pclk_div & 0x1f);
	ret |= ov3660_write_reg(i2c, VFIFO_CTRL0C, pclk_manual ? 0x22 : 0x20);

	return ret < 0 ? ret : 0;
}

static int ov3660_set_image_options(const struct i2c_dt_spec *i2c, bool binning)
{
	uint8_t reg20 = binning ? 0x01 : 0x40;
	uint8_t reg21 = 0x00;
	uint8_t reg4514 = binning ? 0xaa : 0x88;
	int ret;

	ret = ov3660_write_reg(i2c, TIMING_TC_REG20, reg20);
	ret |= ov3660_write_reg(i2c, TIMING_TC_REG21, reg21);
	ret |= ov3660_write_reg(i2c, 0x4514, reg4514);

	if (binning) {
		ret |= ov3660_write_reg(i2c, 0x4520, 0x0b);
		ret |= ov3660_write_reg(i2c, X_INCREMENT, 0x31);
		ret |= ov3660_write_reg(i2c, Y_INCREMENT, 0x31);
	} else {
		ret |= ov3660_write_reg(i2c, 0x4520, 0xb0);
		ret |= ov3660_write_reg(i2c, X_INCREMENT, 0x11);
		ret |= ov3660_write_reg(i2c, Y_INCREMENT, 0x11);
	}

	return ret < 0 ? ret : 0;
}

static int ov3660_set_framesize(const struct device *dev,
				const struct ov3660_resolution *res,
				bool jpeg)
{
	const struct ov3660_config *cfg = dev->config;
	const ratio_settings_t *settings = &ratio_table[res->ratio];
	bool binning;
	bool scale;
	int ret;

	binning = (res->width <= (settings->max_width / 2U) &&
		   res->height <= (settings->max_height / 2U));
	scale = !((res->width == settings->max_width && res->height == settings->max_height) ||
		  (res->width == (settings->max_width / 2U) &&
		   res->height == (settings->max_height / 2U)));

	ret = ov3660_write_addr_reg(&cfg->i2c, X_ADDR_ST_H, settings->start_x,
				       settings->start_y);
	ret |= ov3660_write_addr_reg(&cfg->i2c, X_ADDR_END_H, settings->end_x,
					settings->end_y);
	ret |= ov3660_write_addr_reg(&cfg->i2c, X_OUTPUT_SIZE_H, res->width,
					res->height);
	if (binning) {
		ret |= ov3660_write_addr_reg(&cfg->i2c, X_TOTAL_SIZE_H,
						settings->total_x,
						(settings->total_y / 2U) + 1U);
		ret |= ov3660_write_addr_reg(&cfg->i2c, X_OFFSET_H, 8, 2);
	} else {
		ret |= ov3660_write_addr_reg(&cfg->i2c, X_TOTAL_SIZE_H,
						settings->total_x, settings->total_y);
		ret |= ov3660_write_addr_reg(&cfg->i2c, X_OFFSET_H, 16, 6);
	}
	ret |= ov3660_set_reg_bits(&cfg->i2c, ISP_CONTROL_01, 0x20, scale);
	ret |= ov3660_set_image_options(&cfg->i2c, binning);

	if (ret < 0) {
		return ret;
	}

	if (jpeg) {
		return ov3660_set_pll(&cfg->i2c, false, 24, 1, 3, false, 0, true, 8);
	}

	if (res->width > 480 || res->height > 320) {
		return ov3660_set_pll(&cfg->i2c, false, 4, 1, 0, false, 2, true, 2);
	}

	if (res->width >= 320 || res->height >= 240) {
		return ov3660_set_pll(&cfg->i2c, false, 8, 1, 0, false, 2, true, 4);
	}

	return ov3660_set_pll(&cfg->i2c, false, 8, 1, 0, false, 0, true, 8);
}

static int ov3660_read_id(const struct i2c_dt_spec *i2c, uint16_t *id);

static int ov3660_set_fmt(const struct device *dev, struct video_format *fmt)
{
	struct ov3660_data *data = dev->data;
	const struct ov3660_config *cfg = dev->config;
	const struct ov3660_resolution *res;
	int ret;

	if (fmt->type != VIDEO_BUF_TYPE_OUTPUT) {
		return -EINVAL;
	}

	if (fmt->pixelformat != VIDEO_PIX_FMT_RGB565 &&
	    fmt->pixelformat != VIDEO_PIX_FMT_JPEG) {
		LOG_ERR("unsupported pixel format %s", VIDEO_FOURCC_TO_STR(fmt->pixelformat));
		return -ENOTSUP;
	}

	res = ov3660_find_resolution(fmt->width, fmt->height);
	if (res == NULL) {
		LOG_ERR("unsupported resolution %ux%u", fmt->width, fmt->height);
		return -ENOTSUP;
	}

	if (!i2c_is_ready_dt(&cfg->i2c)) {
		LOG_ERR("I2C bus is not ready");
		return -ENODEV;
	}

	if (!data->initialized) {
		uint16_t id;

		ret = ov3660_read_id(&cfg->i2c, &id);
		if (ret < 0) {
			return ret;
		}
		if (id != OV3660_CHIP_ID) {
			LOG_ERR("unexpected sensor id 0x%04x", id);
			return -ENODEV;
		}

		ret = ov3660_write_regs(&cfg->i2c, sensor_default_regs);
		if (ret < 0) {
			return ret;
		}

		ret = ov3660_set_ae_level(&cfg->i2c, 0);
		if (ret < 0) {
			return ret;
		}
		data->initialized = true;
		LOG_INF("OV3660 detected id=0x%04x addr=0x%02x", id, cfg->i2c.addr);
	}

	if (fmt->pixelformat == VIDEO_PIX_FMT_JPEG) {
		ret = ov3660_write_regs(&cfg->i2c, sensor_fmt_jpeg);
	} else {
		ret = ov3660_write_regs(&cfg->i2c, sensor_fmt_rgb565);
	}
	if (ret < 0) {
		return ret;
	}

	ret = ov3660_set_framesize(dev, res, fmt->pixelformat == VIDEO_PIX_FMT_JPEG);
	if (ret < 0) {
		return ret;
	}

	ret = video_estimate_fmt_size(fmt);
	if (ret < 0) {
		return ret;
	}

	data->fmt = *fmt;
	LOG_INF("OV3660 format %s %ux%u size=%u", VIDEO_FOURCC_TO_STR(fmt->pixelformat),
		fmt->width, fmt->height, fmt->size);
	return 0;
}

static int ov3660_get_fmt(const struct device *dev, struct video_format *fmt)
{
	struct ov3660_data *data = dev->data;

	*fmt = data->fmt;
	return 0;
}

static int ov3660_get_caps(const struct device *dev, struct video_caps *caps)
{
	ARG_UNUSED(dev);

	caps->format_caps = ov3660_fmts;
	return 0;
}

static int ov3660_set_stream(const struct device *dev, bool enable, enum video_buf_type type)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(enable);

	return type == VIDEO_BUF_TYPE_OUTPUT ? 0 : -EINVAL;
}

static DEVICE_API(video, ov3660_driver_api) = {
	.set_format = ov3660_set_fmt,
	.get_format = ov3660_get_fmt,
	.get_caps = ov3660_get_caps,
	.set_stream = ov3660_set_stream,
};

static int ov3660_read_id(const struct i2c_dt_spec *i2c, uint16_t *id)
{
	uint8_t high;
	uint8_t low;
	int ret;

	ret = ov3660_read_reg(i2c, OV3660_REG_PIDH, &high);
	if (ret < 0) {
		return ret;
	}

	ret = ov3660_read_reg(i2c, OV3660_REG_PIDL, &low);
	if (ret < 0) {
		return ret;
	}

	*id = ((uint16_t)high << 8) | low;
	return 0;
}

static int ov3660_init(const struct device *dev)
{
	struct ov3660_data *data = dev->data;

	data->fmt = (struct video_format){
		.type = VIDEO_BUF_TYPE_OUTPUT,
		.pixelformat = VIDEO_PIX_FMT_RGB565,
		.width = 240,
		.height = 240,
	};
	(void)video_estimate_fmt_size(&data->fmt);

	return 0;
}

#define OV3660_DEFINE(inst)                                                                         \
	static struct ov3660_data ov3660_data_##inst;                                                \
	static const struct ov3660_config ov3660_config_##inst = {                                    \
		.i2c = I2C_DT_SPEC_INST_GET(inst),                                                     \
	};                                                                                           \
	DEVICE_DT_INST_DEFINE(inst, ov3660_init, NULL, &ov3660_data_##inst,                          \
			      &ov3660_config_##inst, POST_KERNEL, CONFIG_VIDEO_INIT_PRIORITY,              \
			      &ov3660_driver_api);

DT_INST_FOREACH_STATUS_OKAY(OV3660_DEFINE)

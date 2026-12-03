// SPDX-License-Identifier: GPL-2.0-only
/*
 * Driver for Samsung S5K5E3YX 5MP RAW CMOS image sensor.
 *
 * Copyright (C) 2026 Udara Vima / j2y18lte-linux contributors
 */

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/consumer.h>
#include <linux/units.h>
#include <media/v4l2-cci.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-fwnode.h>

#define S5K5E3YX_MCLK_FREQ_24MHZ	(24 * HZ_PER_MHZ)
#define S5K5E3YX_LINK_FREQ_448MHZ	(448ULL * HZ_PER_MHZ)
#define S5K5E3YX_DATA_LANES		2
#define S5K5E3YX_BPP			10

#define S5K5E3YX_NATIVE_WIDTH		2576
#define S5K5E3YX_NATIVE_HEIGHT		1932

#define S5K5E3YX_REG_CHIP_ID		CCI_REG16(0x0000)
#define S5K5E3YX_CHIP_ID		0x5e30

#define S5K5E3YX_REG_MODE_SELECT	CCI_REG8(0x0100)
#define S5K5E3YX_MODE_STANDBY		0x00
#define S5K5E3YX_MODE_STREAMING		0x01

#define S5K5E3YX_REG_ORIENTATION	CCI_REG8(0x0101)
#define S5K5E3YX_ORIENTATION_HFLIP	BIT(0)
#define S5K5E3YX_ORIENTATION_VFLIP	BIT(1)

#define S5K5E3YX_REG_GROUP_HOLD		CCI_REG8(0x0104)

#define S5K5E3YX_REG_EXPOSURE		CCI_REG16(0x0202)
#define S5K5E3YX_EXPOSURE_MIN		4
#define S5K5E3YX_EXPOSURE_STEP		1
#define S5K5E3YX_EXPOSURE_MARGIN	8

#define S5K5E3YX_REG_ANALOG_GAIN	CCI_REG16(0x0204)
#define S5K5E3YX_AGAIN_MIN		0x0020	/* 1.0x */
#define S5K5E3YX_AGAIN_MAX		0x0200	/* 16.0x */
#define S5K5E3YX_AGAIN_STEP		1
#define S5K5E3YX_AGAIN_DEFAULT		0x0020

#define S5K5E3YX_REG_VTS		CCI_REG16(0x0340)
#define S5K5E3YX_VTS_MAX		0xffff

#define S5K5E3YX_REG_TEST_PATTERN	CCI_REG8(0x0601)

#define to_s5k5e3yx(_sd)		container_of(_sd, struct s5k5e3yx, sd)

static const char * const s5k5e3yx_supply_names[] = {
	"vdda",
	"vddd",
	"vddio",
};

#define S5K5E3YX_NUM_SUPPLIES		ARRAY_SIZE(s5k5e3yx_supply_names)

static const s64 s5k5e3yx_link_freq_menu[] = {
	S5K5E3YX_LINK_FREQ_448MHZ,
};

static const char * const s5k5e3yx_test_pattern_menu[] = {
	"Disabled",
	"Solid Color",
	"100% Color Bars",
	"Fade to Grey Color Bars",
	"PN9",
};

/* Indexed by (vflip << 1) | hflip; native arrangement is GRBG */
static const u32 s5k5e3yx_mbus_formats[] = {
	MEDIA_BUS_FMT_SGRBG10_1X10,
	MEDIA_BUS_FMT_SRGGB10_1X10,
	MEDIA_BUS_FMT_SBGGR10_1X10,
	MEDIA_BUS_FMT_SGBRG10_1X10,
};

struct s5k5e3yx_reg_list {
	const struct cci_reg_sequence *regs;
	u32 num_regs;
};

struct s5k5e3yx_mode {
	u32 width;
	u32 height;
	u32 hts;
	u32 vts;
	u32 exposure;
	struct v4l2_rect crop;
	struct s5k5e3yx_reg_list reg_list;
};

struct s5k5e3yx {
	struct device *dev;
	struct v4l2_subdev sd;
	struct media_pad pad;
	struct regmap *regmap;

	struct clk *mclk;
	struct gpio_desc *reset_gpio;
	struct regulator_bulk_data supplies[S5K5E3YX_NUM_SUPPLIES];

	struct v4l2_ctrl_handler ctrl_handler;
	struct v4l2_ctrl *link_freq;
	struct v4l2_ctrl *pixel_rate;
	struct v4l2_ctrl *hblank;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *exposure;
	struct v4l2_ctrl *hflip;
	struct v4l2_ctrl *vflip;

	const struct s5k5e3yx_mode *mode;
};

/* Common analog/AFE initialization sequence for 24 MHz EXTCLK */
static const struct cci_reg_sequence s5k5e3yx_init_regs[] = {
	{ CCI_REG8(0x3000), 0x04 },
	{ CCI_REG8(0x3002), 0x03 },
	{ CCI_REG8(0x3003), 0x04 },
	{ CCI_REG8(0x3004), 0x05 },
	{ CCI_REG8(0x3005), 0x00 },
	{ CCI_REG8(0x3006), 0x10 },
	{ CCI_REG8(0x3007), 0x0a },
	{ CCI_REG8(0x3008), 0x55 },
	{ CCI_REG8(0x3039), 0x00 },
	{ CCI_REG8(0x303a), 0x00 },
	{ CCI_REG8(0x303b), 0x00 },
	{ CCI_REG8(0x3009), 0x05 },
	{ CCI_REG8(0x300a), 0x55 },
	{ CCI_REG8(0x300b), 0x38 },
	{ CCI_REG8(0x300c), 0x10 },
	{ CCI_REG8(0x3012), 0x14 },
	{ CCI_REG8(0x3013), 0x00 },
	{ CCI_REG8(0x3014), 0x22 },
	{ CCI_REG8(0x300e), 0x79 },
	{ CCI_REG8(0x3010), 0x68 },
	{ CCI_REG8(0x3019), 0x03 },
	{ CCI_REG8(0x301a), 0x00 },
	{ CCI_REG8(0x301b), 0x06 },
	{ CCI_REG8(0x301c), 0x00 },
	{ CCI_REG8(0x301d), 0x22 },
	{ CCI_REG8(0x301e), 0x00 },
	{ CCI_REG8(0x301f), 0x10 },
	{ CCI_REG8(0x3020), 0x00 },
	{ CCI_REG8(0x3021), 0x00 },
	{ CCI_REG8(0x3022), 0x0a },
	{ CCI_REG8(0x3023), 0x1e },
	{ CCI_REG8(0x3024), 0x00 },
	{ CCI_REG8(0x3025), 0x00 },
	{ CCI_REG8(0x3026), 0x00 },
	{ CCI_REG8(0x3027), 0x00 },
	{ CCI_REG8(0x3028), 0x1a },
	{ CCI_REG8(0x3015), 0x00 },
	{ CCI_REG8(0x3016), 0x84 },
	{ CCI_REG8(0x3017), 0x00 },
	{ CCI_REG8(0x3018), 0xa0 },
	{ CCI_REG8(0x302b), 0x10 },
	{ CCI_REG8(0x302c), 0x0a },
	{ CCI_REG8(0x302d), 0x06 },
	{ CCI_REG8(0x302e), 0x05 },
	{ CCI_REG8(0x302f), 0x0e },
	{ CCI_REG8(0x3030), 0x2f },
	{ CCI_REG8(0x3031), 0x08 },
	{ CCI_REG8(0x3032), 0x05 },
	{ CCI_REG8(0x3033), 0x09 },
	{ CCI_REG8(0x3034), 0x05 },
	{ CCI_REG8(0x3035), 0x00 },
	{ CCI_REG8(0x3036), 0x00 },
	{ CCI_REG8(0x3037), 0x00 },
	{ CCI_REG8(0x3038), 0x00 },
	{ CCI_REG8(0x3088), 0x06 },
	{ CCI_REG8(0x308a), 0x08 },
	{ CCI_REG8(0x308c), 0x05 },
	{ CCI_REG8(0x308e), 0x07 },
	{ CCI_REG8(0x3090), 0x06 },
	{ CCI_REG8(0x3092), 0x08 },
	{ CCI_REG8(0x3094), 0x05 },
	{ CCI_REG8(0x3096), 0x21 },
	{ CCI_REG8(0x3055), 0x9e },
	{ CCI_REG8(0x3099), 0x06 },
	{ CCI_REG8(0x3070), 0x10 },
	{ CCI_REG8(0x3085), 0x31 },
	{ CCI_REG8(0x3086), 0x01 },
	{ CCI_REG8(0x3064), 0x00 },
	{ CCI_REG8(0x3062), 0x08 },
	{ CCI_REG8(0x3061), 0x15 },
	{ CCI_REG8(0x307b), 0x20 },
	{ CCI_REG8(0x3068), 0x01 },
	{ CCI_REG8(0x3074), 0x00 },
	{ CCI_REG8(0x307d), 0x05 },
	{ CCI_REG8(0x3045), 0x01 },
	{ CCI_REG8(0x3046), 0x05 },
	{ CCI_REG8(0x3047), 0x78 },
	{ CCI_REG8(0x307f), 0xb1 },
	{ CCI_REG8(0x3098), 0x01 },
	{ CCI_REG8(0x305c), 0xf6 },
	{ CCI_REG8(0x3063), 0x2f },
	{ CCI_REG8(0x3400), 0x01 },
	{ CCI_REG8(0x3235), 0x49 },
	{ CCI_REG8(0x3233), 0x00 },
	{ CCI_REG8(0x3234), 0x00 },
	{ CCI_REG8(0x3300), 0x0c },
	{ CCI_REG8(0x3203), 0x45 },
	{ CCI_REG8(0x3205), 0x4d },
	{ CCI_REG8(0x320b), 0x40 },
	{ CCI_REG8(0x320c), 0x06 },
	{ CCI_REG8(0x320d), 0xc0 },
	{ CCI_REG8(0x3244), 0x00 },
	{ CCI_REG8(0x3245), 0x00 },
	{ CCI_REG8(0x3246), 0x01 },
	{ CCI_REG8(0x3247), 0x00 },
	{ CCI_REG8(0x3268), 0x88 },
	{ CCI_REG8(0x3269), 0x01 },
};

/* 2576x1932 @ 30fps, 2 lanes, 448 MHz link freq (896 Mbps/lane), RAW10 */
static const struct cci_reg_sequence s5k5e3yx_2576x1932_regs[] = {
	{ CCI_REG8(0x0305), 0x06 },
	{ CCI_REG8(0x0306), 0x00 },
	{ CCI_REG8(0x0307), 0xe0 },
	{ CCI_REG8(0x3c1f), 0x00 },
	{ CCI_REG8(0x0820), 0x03 },
	{ CCI_REG8(0x0821), 0x80 },
	{ CCI_REG8(0x3c1c), 0x58 },
	{ CCI_REG8(0x0114), 0x01 },
	{ CCI_REG8(0x0340), 0x07 },
	{ CCI_REG8(0x0341), 0xe9 },
	{ CCI_REG8(0x0342), 0x0b },
	{ CCI_REG8(0x0343), 0x86 },
	{ CCI_REG8(0x0344), 0x00 },
	{ CCI_REG8(0x0345), 0x00 },
	{ CCI_REG8(0x0346), 0x00 },
	{ CCI_REG8(0x0347), 0x02 },
	{ CCI_REG8(0x0348), 0x0a },
	{ CCI_REG8(0x0349), 0x0f },
	{ CCI_REG8(0x034a), 0x07 },
	{ CCI_REG8(0x034b), 0x8d },
	{ CCI_REG8(0x034c), 0x0a },
	{ CCI_REG8(0x034d), 0x10 },
	{ CCI_REG8(0x034e), 0x07 },
	{ CCI_REG8(0x034f), 0x8c },
	{ CCI_REG8(0x0900), 0x00 },
	{ CCI_REG8(0x0901), 0x00 },
	{ CCI_REG8(0x0383), 0x01 },
	{ CCI_REG8(0x0387), 0x01 },
	{ CCI_REG8(0x0204), 0x00 },
	{ CCI_REG8(0x0205), 0x20 },
	{ CCI_REG8(0x0202), 0x02 },
	{ CCI_REG8(0x0203), 0x00 },
	{ CCI_REG8(0x0200), 0x04 },
	{ CCI_REG8(0x0201), 0x98 },
	{ CCI_REG8(0x3941), 0x04 },
	{ CCI_REG8(0x3942), 0xb5 },
	{ CCI_REG8(0x3924), 0x2f },
	{ CCI_REG8(0x3925), 0x10 },
	{ CCI_REG8(0x3c31), 0x54 },
	{ CCI_REG8(0x3c32), 0x60 },
	{ CCI_REG8(0x3c08), 0x5d },
	{ CCI_REG8(0x3c09), 0xc0 },
	{ CCI_REG8(0x3320), 0x01 },
	{ CCI_REG8(0x0112), 0x0a },
	{ CCI_REG8(0x0113), 0x0a },
};

/* 2560x1440 @ 30fps (16:9 crop), 2 lanes, 448 MHz link freq, RAW10 */
static const struct cci_reg_sequence s5k5e3yx_2560x1440_regs[] = {
	{ CCI_REG8(0x0305), 0x06 },
	{ CCI_REG8(0x0306), 0x00 },
	{ CCI_REG8(0x0307), 0xe0 },
	{ CCI_REG8(0x3c1f), 0x00 },
	{ CCI_REG8(0x0820), 0x03 },
	{ CCI_REG8(0x0821), 0x80 },
	{ CCI_REG8(0x3c1c), 0x58 },
	{ CCI_REG8(0x0114), 0x01 },
	{ CCI_REG8(0x0340), 0x07 },
	{ CCI_REG8(0x0341), 0xe9 },
	{ CCI_REG8(0x0342), 0x0b },
	{ CCI_REG8(0x0343), 0x86 },
	{ CCI_REG8(0x0344), 0x00 },
	{ CCI_REG8(0x0345), 0x08 },
	{ CCI_REG8(0x0346), 0x00 },
	{ CCI_REG8(0x0347), 0xf8 },
	{ CCI_REG8(0x0348), 0x0a },
	{ CCI_REG8(0x0349), 0x07 },
	{ CCI_REG8(0x034a), 0x06 },
	{ CCI_REG8(0x034b), 0x97 },
	{ CCI_REG8(0x034c), 0x0a },
	{ CCI_REG8(0x034d), 0x00 },
	{ CCI_REG8(0x034e), 0x05 },
	{ CCI_REG8(0x034f), 0xa0 },
	{ CCI_REG8(0x0900), 0x00 },
	{ CCI_REG8(0x0901), 0x00 },
	{ CCI_REG8(0x0383), 0x01 },
	{ CCI_REG8(0x0387), 0x01 },
	{ CCI_REG8(0x0204), 0x00 },
	{ CCI_REG8(0x0205), 0x20 },
	{ CCI_REG8(0x0202), 0x02 },
	{ CCI_REG8(0x0203), 0x00 },
	{ CCI_REG8(0x0200), 0x04 },
	{ CCI_REG8(0x0201), 0x98 },
	{ CCI_REG8(0x3941), 0x04 },
	{ CCI_REG8(0x3942), 0xb5 },
	{ CCI_REG8(0x3924), 0x2f },
	{ CCI_REG8(0x3925), 0x10 },
	{ CCI_REG8(0x3c31), 0x54 },
	{ CCI_REG8(0x3c32), 0x60 },
	{ CCI_REG8(0x3c08), 0x5d },
	{ CCI_REG8(0x3c09), 0xc0 },
	{ CCI_REG8(0x3320), 0x01 },
	{ CCI_REG8(0x0112), 0x0a },
	{ CCI_REG8(0x0113), 0x0a },
};

/* 640x480 @ 120fps (4x4 binned), 2 lanes, 448 MHz link freq, RAW10 */
static const struct cci_reg_sequence s5k5e3yx_640x480_regs[] = {
	{ CCI_REG8(0x0305), 0x06 },
	{ CCI_REG8(0x0306), 0x00 },
	{ CCI_REG8(0x0307), 0xe0 },
	{ CCI_REG8(0x3c1f), 0x00 },
	{ CCI_REG8(0x0820), 0x03 },
	{ CCI_REG8(0x0821), 0x80 },
	{ CCI_REG8(0x3c1c), 0x58 },
	{ CCI_REG8(0x0114), 0x01 },
	{ CCI_REG8(0x0340), 0x01 },
	{ CCI_REG8(0x0341), 0xfa },
	{ CCI_REG8(0x0342), 0x0b },
	{ CCI_REG8(0x0343), 0x86 },
	{ CCI_REG8(0x0344), 0x00 },
	{ CCI_REG8(0x0345), 0x08 },
	{ CCI_REG8(0x0346), 0x00 },
	{ CCI_REG8(0x0347), 0x08 },
	{ CCI_REG8(0x0348), 0x0a },
	{ CCI_REG8(0x0349), 0x07 },
	{ CCI_REG8(0x034a), 0x07 },
	{ CCI_REG8(0x034b), 0x87 },
	{ CCI_REG8(0x034c), 0x02 },
	{ CCI_REG8(0x034d), 0x80 },
	{ CCI_REG8(0x034e), 0x01 },
	{ CCI_REG8(0x034f), 0xe0 },
	{ CCI_REG8(0x0900), 0x01 },
	{ CCI_REG8(0x0901), 0x44 },
	{ CCI_REG8(0x0383), 0x03 },
	{ CCI_REG8(0x0387), 0x07 },
	{ CCI_REG8(0x0204), 0x00 },
	{ CCI_REG8(0x0205), 0x20 },
	{ CCI_REG8(0x0202), 0x01 },
	{ CCI_REG8(0x0203), 0xf4 },
	{ CCI_REG8(0x0200), 0x04 },
	{ CCI_REG8(0x0201), 0x98 },
	{ CCI_REG8(0x3941), 0x04 },
	{ CCI_REG8(0x3942), 0xb5 },
	{ CCI_REG8(0x3924), 0x2f },
	{ CCI_REG8(0x3925), 0x10 },
	{ CCI_REG8(0x3c31), 0x54 },
	{ CCI_REG8(0x3c32), 0x60 },
	{ CCI_REG8(0x3c08), 0x5d },
	{ CCI_REG8(0x3c09), 0xc0 },
	{ CCI_REG8(0x3320), 0x01 },
	{ CCI_REG8(0x0112), 0x0a },
	{ CCI_REG8(0x0113), 0x0a },
};

static const struct s5k5e3yx_mode s5k5e3yx_supported_modes[] = {
	{
		.width = 2576,
		.height = 1932,
		.hts = 2950,
		.vts = 2025,
		.exposure = 512,
		.crop = { .left = 0, .top = 2, .width = 2576, .height = 1932 },
		.reg_list = {
			.regs = s5k5e3yx_2576x1932_regs,
			.num_regs = ARRAY_SIZE(s5k5e3yx_2576x1932_regs),
		},
	},
	{
		.width = 2560,
		.height = 1440,
		.hts = 2950,
		.vts = 2025,
		.exposure = 512,
		.crop = { .left = 8, .top = 248, .width = 2560, .height = 1440 },
		.reg_list = {
			.regs = s5k5e3yx_2560x1440_regs,
			.num_regs = ARRAY_SIZE(s5k5e3yx_2560x1440_regs),
		},
	},
	{
		.width = 640,
		.height = 480,
		.hts = 2950,
		.vts = 506,
		.exposure = 500,
		.crop = { .left = 8, .top = 8, .width = 2560, .height = 1920 },
		.reg_list = {
			.regs = s5k5e3yx_640x480_regs,
			.num_regs = ARRAY_SIZE(s5k5e3yx_640x480_regs),
		},
	},
};

static u32 s5k5e3yx_get_format_code(struct s5k5e3yx *s5k5e3yx)
{
	unsigned int idx;

	idx = (s5k5e3yx->vflip->val ? 2 : 0) | (s5k5e3yx->hflip->val ? 1 : 0);
	return s5k5e3yx_mbus_formats[idx];
}

static inline u64 s5k5e3yx_freq_to_pixel_rate(u64 freq)
{
	return div_u64(freq * 2 * S5K5E3YX_DATA_LANES, S5K5E3YX_BPP);
}

static int s5k5e3yx_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct s5k5e3yx *s5k5e3yx = container_of(ctrl->handler,
						 struct s5k5e3yx, ctrl_handler);
	const struct s5k5e3yx_mode *mode = s5k5e3yx->mode;
	s64 exposure_max;
	int ret = 0;

	if (ctrl->id == V4L2_CID_VBLANK) {
		exposure_max = mode->height + ctrl->val - S5K5E3YX_EXPOSURE_MARGIN;
		__v4l2_ctrl_modify_range(s5k5e3yx->exposure,
					 s5k5e3yx->exposure->minimum,
					 exposure_max,
					 s5k5e3yx->exposure->step,
					 min_t(s64, s5k5e3yx->exposure->default_value,
					       exposure_max));
	}

	if (!pm_runtime_get_if_active(s5k5e3yx->dev))
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_ANALOGUE_GAIN:
		ret = cci_write(s5k5e3yx->regmap, S5K5E3YX_REG_ANALOG_GAIN,
				ctrl->val, NULL);
		break;
	case V4L2_CID_EXPOSURE:
		ret = cci_write(s5k5e3yx->regmap, S5K5E3YX_REG_EXPOSURE,
				ctrl->val, NULL);
		break;
	case V4L2_CID_VBLANK:
		ret = cci_write(s5k5e3yx->regmap, S5K5E3YX_REG_VTS,
				ctrl->val + mode->height, NULL);
		break;
	case V4L2_CID_HFLIP:
	case V4L2_CID_VFLIP:
		ret = cci_write(s5k5e3yx->regmap, S5K5E3YX_REG_ORIENTATION,
				(s5k5e3yx->vflip->val ? S5K5E3YX_ORIENTATION_VFLIP : 0) |
				(s5k5e3yx->hflip->val ? S5K5E3YX_ORIENTATION_HFLIP : 0),
				NULL);
		break;
	case V4L2_CID_TEST_PATTERN:
		ret = cci_write(s5k5e3yx->regmap, S5K5E3YX_REG_TEST_PATTERN,
				ctrl->val, NULL);
		break;
	default:
		ret = -EINVAL;
		break;
	}

	pm_runtime_put(s5k5e3yx->dev);

	return ret;
}

static const struct v4l2_ctrl_ops s5k5e3yx_ctrl_ops = {
	.s_ctrl = s5k5e3yx_set_ctrl,
};

static int s5k5e3yx_init_controls(struct s5k5e3yx *s5k5e3yx)
{
	struct v4l2_ctrl_handler *hdlr = &s5k5e3yx->ctrl_handler;
	const struct s5k5e3yx_mode *mode = s5k5e3yx->mode;
	s64 pixel_rate, hblank, vblank, exposure_max;
	struct v4l2_fwnode_device_properties props;
	int ret;

	v4l2_ctrl_handler_init(hdlr, 11);

	s5k5e3yx->link_freq = v4l2_ctrl_new_int_menu(hdlr, &s5k5e3yx_ctrl_ops,
						     V4L2_CID_LINK_FREQ,
						     ARRAY_SIZE(s5k5e3yx_link_freq_menu) - 1,
						     0, s5k5e3yx_link_freq_menu);
	if (s5k5e3yx->link_freq)
		s5k5e3yx->link_freq->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	pixel_rate = s5k5e3yx_freq_to_pixel_rate(s5k5e3yx_link_freq_menu[0]);
	s5k5e3yx->pixel_rate = v4l2_ctrl_new_std(hdlr, &s5k5e3yx_ctrl_ops,
						 V4L2_CID_PIXEL_RATE,
						 0, pixel_rate, 1, pixel_rate);

	hblank = mode->hts - mode->width;
	s5k5e3yx->hblank = v4l2_ctrl_new_std(hdlr, &s5k5e3yx_ctrl_ops,
					     V4L2_CID_HBLANK,
					     hblank, hblank, 1, hblank);
	if (s5k5e3yx->hblank)
		s5k5e3yx->hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	vblank = mode->vts - mode->height;
	s5k5e3yx->vblank = v4l2_ctrl_new_std(hdlr, &s5k5e3yx_ctrl_ops,
					     V4L2_CID_VBLANK,
					     vblank,
					     S5K5E3YX_VTS_MAX - mode->height,
					     1, vblank);

	v4l2_ctrl_new_std(hdlr, &s5k5e3yx_ctrl_ops, V4L2_CID_ANALOGUE_GAIN,
			  S5K5E3YX_AGAIN_MIN, S5K5E3YX_AGAIN_MAX,
			  S5K5E3YX_AGAIN_STEP, S5K5E3YX_AGAIN_DEFAULT);

	exposure_max = mode->vts - S5K5E3YX_EXPOSURE_MARGIN;
	s5k5e3yx->exposure = v4l2_ctrl_new_std(hdlr, &s5k5e3yx_ctrl_ops,
					       V4L2_CID_EXPOSURE,
					       S5K5E3YX_EXPOSURE_MIN,
					       exposure_max,
					       S5K5E3YX_EXPOSURE_STEP,
					       mode->exposure);

	v4l2_ctrl_new_std_menu_items(hdlr, &s5k5e3yx_ctrl_ops,
				     V4L2_CID_TEST_PATTERN,
				     ARRAY_SIZE(s5k5e3yx_test_pattern_menu) - 1,
				     0, 0, s5k5e3yx_test_pattern_menu);

	s5k5e3yx->hflip = v4l2_ctrl_new_std(hdlr, &s5k5e3yx_ctrl_ops,
					    V4L2_CID_HFLIP, 0, 1, 1, 0);
	if (s5k5e3yx->hflip)
		s5k5e3yx->hflip->flags |= V4L2_CTRL_FLAG_MODIFY_LAYOUT;

	s5k5e3yx->vflip = v4l2_ctrl_new_std(hdlr, &s5k5e3yx_ctrl_ops,
					    V4L2_CID_VFLIP, 0, 1, 1, 0);
	if (s5k5e3yx->vflip)
		s5k5e3yx->vflip->flags |= V4L2_CTRL_FLAG_MODIFY_LAYOUT;

	if (hdlr->error) {
		ret = hdlr->error;
		goto err_free;
	}

	ret = v4l2_fwnode_device_parse(s5k5e3yx->dev, &props);
	if (ret)
		goto err_free;

	ret = v4l2_ctrl_new_fwnode_properties(hdlr, &s5k5e3yx_ctrl_ops, &props);
	if (ret)
		goto err_free;

	s5k5e3yx->sd.ctrl_handler = hdlr;

	return 0;

err_free:
	v4l2_ctrl_handler_free(hdlr);
	return ret;
}

static int s5k5e3yx_enable_streams(struct v4l2_subdev *sd,
				   struct v4l2_subdev_state *state, u32 pad,
				   u64 streams_mask)
{
	struct s5k5e3yx *s5k5e3yx = to_s5k5e3yx(sd);
	const struct s5k5e3yx_reg_list *reg_list = &s5k5e3yx->mode->reg_list;
	int ret = 0;

	ret = pm_runtime_resume_and_get(s5k5e3yx->dev);
	if (ret)
		return ret;

	cci_multi_reg_write(s5k5e3yx->regmap, s5k5e3yx_init_regs,
			    ARRAY_SIZE(s5k5e3yx_init_regs), &ret);
	cci_multi_reg_write(s5k5e3yx->regmap, reg_list->regs,
			    reg_list->num_regs, &ret);
	if (ret)
		goto err_rpm;

	ret = __v4l2_ctrl_handler_setup(s5k5e3yx->sd.ctrl_handler);
	if (ret)
		goto err_rpm;

	ret = cci_write(s5k5e3yx->regmap, S5K5E3YX_REG_MODE_SELECT,
			S5K5E3YX_MODE_STREAMING, NULL);
	if (ret)
		goto err_rpm;

	return 0;

err_rpm:
	dev_err(s5k5e3yx->dev, "failed to start streaming: %d\n", ret);
	pm_runtime_put_autosuspend(s5k5e3yx->dev);
	return ret;
}

static int s5k5e3yx_disable_streams(struct v4l2_subdev *sd,
				    struct v4l2_subdev_state *state, u32 pad,
				    u64 streams_mask)
{
	struct s5k5e3yx *s5k5e3yx = to_s5k5e3yx(sd);
	int ret;

	ret = cci_write(s5k5e3yx->regmap, S5K5E3YX_REG_MODE_SELECT,
			S5K5E3YX_MODE_STANDBY, NULL);
	if (ret)
		dev_err(s5k5e3yx->dev, "failed to stop streaming: %d\n", ret);

	pm_runtime_put_autosuspend(s5k5e3yx->dev);

	return ret;
}

static void s5k5e3yx_update_pad_format(struct s5k5e3yx *s5k5e3yx,
				       const struct s5k5e3yx_mode *mode,
				       struct v4l2_mbus_framefmt *fmt)
{
	fmt->code = s5k5e3yx_get_format_code(s5k5e3yx);
	fmt->width = mode->width;
	fmt->height = mode->height;
	fmt->field = V4L2_FIELD_NONE;
	fmt->colorspace = V4L2_COLORSPACE_RAW;
	fmt->ycbcr_enc = V4L2_YCBCR_ENC_DEFAULT;
	fmt->quantization = V4L2_QUANTIZATION_FULL_RANGE;
	fmt->xfer_func = V4L2_XFER_FUNC_NONE;
}

static int s5k5e3yx_set_pad_format(struct v4l2_subdev *sd,
				   struct v4l2_subdev_state *state,
				   struct v4l2_subdev_format *fmt)
{
	struct s5k5e3yx *s5k5e3yx = to_s5k5e3yx(sd);
	const struct s5k5e3yx_mode *mode;
	s64 hblank, vblank, exposure_max;

	mode = v4l2_find_nearest_size(s5k5e3yx_supported_modes,
				      ARRAY_SIZE(s5k5e3yx_supported_modes),
				      width, height,
				      fmt->format.width, fmt->format.height);

	s5k5e3yx_update_pad_format(s5k5e3yx, mode, &fmt->format);

	if (fmt->which == V4L2_SUBDEV_FORMAT_TRY || s5k5e3yx->mode == mode)
		goto set_format;

	hblank = mode->hts - mode->width;
	__v4l2_ctrl_modify_range(s5k5e3yx->hblank, hblank, hblank, 1, hblank);

	vblank = mode->vts - mode->height;
	__v4l2_ctrl_modify_range(s5k5e3yx->vblank, vblank,
				 S5K5E3YX_VTS_MAX - mode->height, 1, vblank);
	__v4l2_ctrl_s_ctrl(s5k5e3yx->vblank, vblank);

	exposure_max = mode->vts - S5K5E3YX_EXPOSURE_MARGIN;
	__v4l2_ctrl_modify_range(s5k5e3yx->exposure, S5K5E3YX_EXPOSURE_MIN,
				 exposure_max, S5K5E3YX_EXPOSURE_STEP,
				 mode->exposure);
	__v4l2_ctrl_s_ctrl(s5k5e3yx->exposure, mode->exposure);

	if (s5k5e3yx->sd.ctrl_handler->error)
		return s5k5e3yx->sd.ctrl_handler->error;

	s5k5e3yx->mode = mode;

set_format:
	*v4l2_subdev_state_get_format(state, 0) = fmt->format;

	return 0;
}

static int s5k5e3yx_enum_mbus_code(struct v4l2_subdev *sd,
				   struct v4l2_subdev_state *sd_state,
				   struct v4l2_subdev_mbus_code_enum *code)
{
	struct s5k5e3yx *s5k5e3yx = to_s5k5e3yx(sd);

	if (code->index > 0)
		return -EINVAL;

	code->code = s5k5e3yx_get_format_code(s5k5e3yx);

	return 0;
}

static int s5k5e3yx_enum_frame_size(struct v4l2_subdev *sd,
				    struct v4l2_subdev_state *sd_state,
				    struct v4l2_subdev_frame_size_enum *fse)
{
	struct s5k5e3yx *s5k5e3yx = to_s5k5e3yx(sd);

	if (fse->index >= ARRAY_SIZE(s5k5e3yx_supported_modes))
		return -EINVAL;

	if (fse->code != s5k5e3yx_get_format_code(s5k5e3yx))
		return -EINVAL;

	fse->min_width = s5k5e3yx_supported_modes[fse->index].width;
	fse->max_width = fse->min_width;
	fse->min_height = s5k5e3yx_supported_modes[fse->index].height;
	fse->max_height = fse->min_height;

	return 0;
}

static int s5k5e3yx_get_selection(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *sd_state,
				  struct v4l2_subdev_selection *sel)
{
	struct s5k5e3yx *s5k5e3yx = to_s5k5e3yx(sd);

	switch (sel->target) {
	case V4L2_SEL_TGT_CROP:
		sel->r = s5k5e3yx->mode->crop;
		return 0;
	case V4L2_SEL_TGT_NATIVE_SIZE:
	case V4L2_SEL_TGT_CROP_BOUNDS:
	case V4L2_SEL_TGT_CROP_DEFAULT:
		sel->r.left = 0;
		sel->r.top = 0;
		sel->r.width = S5K5E3YX_NATIVE_WIDTH;
		sel->r.height = S5K5E3YX_NATIVE_HEIGHT;
		return 0;
	default:
		return -EINVAL;
	}
}

static int s5k5e3yx_init_state(struct v4l2_subdev *sd,
			       struct v4l2_subdev_state *state)
{
	struct s5k5e3yx *s5k5e3yx = to_s5k5e3yx(sd);
	struct v4l2_subdev_format fmt = {
		.which = V4L2_SUBDEV_FORMAT_TRY,
		.pad = 0,
		.format = {
			.width = s5k5e3yx->mode->width,
			.height = s5k5e3yx->mode->height,
		},
	};

	return s5k5e3yx_set_pad_format(sd, state, &fmt);
}

static const struct v4l2_subdev_video_ops s5k5e3yx_video_ops = {
	.s_stream = v4l2_subdev_s_stream_helper,
};

static const struct v4l2_subdev_pad_ops s5k5e3yx_pad_ops = {
	.set_fmt = s5k5e3yx_set_pad_format,
	.get_fmt = v4l2_subdev_get_fmt,
	.get_selection = s5k5e3yx_get_selection,
	.enum_mbus_code = s5k5e3yx_enum_mbus_code,
	.enum_frame_size = s5k5e3yx_enum_frame_size,
	.enable_streams = s5k5e3yx_enable_streams,
	.disable_streams = s5k5e3yx_disable_streams,
};

static const struct v4l2_subdev_ops s5k5e3yx_subdev_ops = {
	.video = &s5k5e3yx_video_ops,
	.pad = &s5k5e3yx_pad_ops,
};

static const struct v4l2_subdev_internal_ops s5k5e3yx_internal_ops = {
	.init_state = s5k5e3yx_init_state,
};

static const struct media_entity_operations s5k5e3yx_entity_ops = {
	.link_validate = v4l2_subdev_link_validate,
};

static int s5k5e3yx_identify_sensor(struct s5k5e3yx *s5k5e3yx)
{
	u64 val;
	int ret;

	ret = cci_read(s5k5e3yx->regmap, S5K5E3YX_REG_CHIP_ID, &val, NULL);
	if (ret) {
		dev_err(s5k5e3yx->dev, "failed to read chip id: %d\n", ret);
		return ret;
	}

	if (val != S5K5E3YX_CHIP_ID) {
		dev_err(s5k5e3yx->dev, "chip id mismatch: expected 0x%04x, got 0x%04llx\n",
			S5K5E3YX_CHIP_ID, val);
		return -ENODEV;
	}

	dev_info(s5k5e3yx->dev, "identified Samsung S5K5E3YX (chip id 0x%04llx)\n", val);

	return 0;
}

static int s5k5e3yx_check_hwcfg(struct s5k5e3yx *s5k5e3yx)
{
	struct fwnode_handle *fwnode = dev_fwnode(s5k5e3yx->dev);
	struct fwnode_handle *ep;
	struct v4l2_fwnode_endpoint bus_cfg = {
		.bus_type = V4L2_MBUS_CSI2_DPHY,
	};
	unsigned long freq_bitmap;
	int ret;

	if (!fwnode)
		return -ENODEV;

	ep = fwnode_graph_get_next_endpoint(fwnode, NULL);
	if (!ep)
		return -EINVAL;

	ret = v4l2_fwnode_endpoint_alloc_parse(ep, &bus_cfg);
	fwnode_handle_put(ep);
	if (ret)
		return ret;

	if (bus_cfg.bus.mipi_csi2.num_data_lanes != S5K5E3YX_DATA_LANES) {
		dev_err(s5k5e3yx->dev, "invalid number of data lanes: %u (expected %u)\n",
			bus_cfg.bus.mipi_csi2.num_data_lanes, S5K5E3YX_DATA_LANES);
		ret = -EINVAL;
		goto out_free;
	}

	ret = v4l2_link_freq_to_bitmap(s5k5e3yx->dev, bus_cfg.link_frequencies,
				       bus_cfg.nr_of_link_frequencies,
				       s5k5e3yx_link_freq_menu,
				       ARRAY_SIZE(s5k5e3yx_link_freq_menu),
				       &freq_bitmap);

out_free:
	v4l2_fwnode_endpoint_free(&bus_cfg);
	return ret;
}

static int s5k5e3yx_power_on(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5k5e3yx *s5k5e3yx = to_s5k5e3yx(sd);
	int ret;

	/* Hold sensor in reset before bringing up supplies */
	gpiod_set_value_cansleep(s5k5e3yx->reset_gpio, 1);

	ret = regulator_bulk_enable(S5K5E3YX_NUM_SUPPLIES, s5k5e3yx->supplies);
	if (ret)
		return ret;

	usleep_range(2000, 3000);

	gpiod_set_value_cansleep(s5k5e3yx->reset_gpio, 0);
	usleep_range(2000, 3000);

	ret = clk_prepare_enable(s5k5e3yx->mclk);
	if (ret) {
		gpiod_set_value_cansleep(s5k5e3yx->reset_gpio, 1);
		regulator_bulk_disable(S5K5E3YX_NUM_SUPPLIES, s5k5e3yx->supplies);
		return ret;
	}

	usleep_range(2000, 3000);

	return 0;
}

static int s5k5e3yx_power_off(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5k5e3yx *s5k5e3yx = to_s5k5e3yx(sd);

	gpiod_set_value_cansleep(s5k5e3yx->reset_gpio, 1);
	clk_disable_unprepare(s5k5e3yx->mclk);
	regulator_bulk_disable(S5K5E3YX_NUM_SUPPLIES, s5k5e3yx->supplies);

	return 0;
}

static int s5k5e3yx_probe(struct i2c_client *client)
{
	struct s5k5e3yx *s5k5e3yx;
	unsigned long freq;
	unsigned int i;
	int ret;

	s5k5e3yx = devm_kzalloc(&client->dev, sizeof(*s5k5e3yx), GFP_KERNEL);
	if (!s5k5e3yx)
		return -ENOMEM;

	s5k5e3yx->dev = &client->dev;
	v4l2_i2c_subdev_init(&s5k5e3yx->sd, client, &s5k5e3yx_subdev_ops);

	s5k5e3yx->regmap = devm_cci_regmap_init_i2c(client, 16);
	if (IS_ERR(s5k5e3yx->regmap))
		return dev_err_probe(s5k5e3yx->dev, PTR_ERR(s5k5e3yx->regmap),
				     "failed to init CCI regmap\n");

	s5k5e3yx->mclk = devm_v4l2_sensor_clk_get(s5k5e3yx->dev, NULL);
	if (IS_ERR(s5k5e3yx->mclk))
		return dev_err_probe(s5k5e3yx->dev, PTR_ERR(s5k5e3yx->mclk),
				     "failed to get MCLK\n");

	freq = clk_get_rate(s5k5e3yx->mclk);
	if (freq != S5K5E3YX_MCLK_FREQ_24MHZ)
		return dev_err_probe(s5k5e3yx->dev, -EINVAL,
				     "unsupported MCLK rate %lu Hz\n", freq);

	ret = s5k5e3yx_check_hwcfg(s5k5e3yx);
	if (ret)
		return dev_err_probe(s5k5e3yx->dev, ret,
				     "failed to parse endpoint configuration\n");

	s5k5e3yx->reset_gpio = devm_gpiod_get_optional(s5k5e3yx->dev, "reset",
						       GPIOD_OUT_HIGH);
	if (IS_ERR(s5k5e3yx->reset_gpio))
		return dev_err_probe(s5k5e3yx->dev, PTR_ERR(s5k5e3yx->reset_gpio),
				     "failed to get reset GPIO\n");

	for (i = 0; i < S5K5E3YX_NUM_SUPPLIES; i++)
		s5k5e3yx->supplies[i].supply = s5k5e3yx_supply_names[i];

	ret = devm_regulator_bulk_get(s5k5e3yx->dev, S5K5E3YX_NUM_SUPPLIES,
				      s5k5e3yx->supplies);
	if (ret)
		return dev_err_probe(s5k5e3yx->dev, ret,
				     "failed to get supply regulators\n");

	ret = s5k5e3yx_power_on(s5k5e3yx->dev);
	if (ret)
		return ret;

	ret = s5k5e3yx_identify_sensor(s5k5e3yx);
	if (ret)
		goto err_power_off;

	s5k5e3yx->mode = &s5k5e3yx_supported_modes[0];
	ret = s5k5e3yx_init_controls(s5k5e3yx);
	if (ret)
		goto err_power_off;

	s5k5e3yx->sd.state_lock = s5k5e3yx->ctrl_handler.lock;
	s5k5e3yx->sd.internal_ops = &s5k5e3yx_internal_ops;
	s5k5e3yx->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	s5k5e3yx->sd.entity.ops = &s5k5e3yx_entity_ops;
	s5k5e3yx->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;
	s5k5e3yx->pad.flags = MEDIA_PAD_FL_SOURCE;

	ret = media_entity_pads_init(&s5k5e3yx->sd.entity, 1, &s5k5e3yx->pad);
	if (ret)
		goto err_ctrl_free;

	ret = v4l2_subdev_init_finalize(&s5k5e3yx->sd);
	if (ret < 0)
		goto err_entity_cleanup;

	pm_runtime_set_active(s5k5e3yx->dev);
	pm_runtime_enable(s5k5e3yx->dev);

	ret = v4l2_async_register_subdev_sensor(&s5k5e3yx->sd);
	if (ret < 0)
		goto err_subdev_cleanup;

	pm_runtime_set_autosuspend_delay(s5k5e3yx->dev, 1000);
	pm_runtime_use_autosuspend(s5k5e3yx->dev);
	pm_runtime_idle(s5k5e3yx->dev);

	return 0;

err_subdev_cleanup:
	v4l2_subdev_cleanup(&s5k5e3yx->sd);
	pm_runtime_disable(s5k5e3yx->dev);
	pm_runtime_set_suspended(s5k5e3yx->dev);

err_entity_cleanup:
	media_entity_cleanup(&s5k5e3yx->sd.entity);

err_ctrl_free:
	v4l2_ctrl_handler_free(s5k5e3yx->sd.ctrl_handler);

err_power_off:
	s5k5e3yx_power_off(s5k5e3yx->dev);

	return ret;
}

static void s5k5e3yx_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct s5k5e3yx *s5k5e3yx = to_s5k5e3yx(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(sd->ctrl_handler);
	pm_runtime_disable(s5k5e3yx->dev);

	if (!pm_runtime_status_suspended(s5k5e3yx->dev)) {
		s5k5e3yx_power_off(s5k5e3yx->dev);
		pm_runtime_set_suspended(s5k5e3yx->dev);
	}
}

static const struct dev_pm_ops s5k5e3yx_pm_ops = {
	SET_RUNTIME_PM_OPS(s5k5e3yx_power_off, s5k5e3yx_power_on, NULL)
};

static const struct of_device_id s5k5e3yx_of_match[] = {
	{ .compatible = "samsung,s5k5e3yx" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, s5k5e3yx_of_match);

static struct i2c_driver s5k5e3yx_i2c_driver = {
	.driver = {
		.name = "s5k5e3yx",
		.pm = &s5k5e3yx_pm_ops,
		.of_match_table = s5k5e3yx_of_match,
	},
	.probe = s5k5e3yx_probe,
	.remove = s5k5e3yx_remove,
};

module_i2c_driver(s5k5e3yx_i2c_driver);

MODULE_DESCRIPTION("Samsung S5K5E3YX 5MP CMOS image sensor driver");
MODULE_LICENSE("GPL");

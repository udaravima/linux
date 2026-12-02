// SPDX-License-Identifier: GPL-2.0-only
/*
 * DRM panel driver for Samsung EA8061S AMS498QV01 540x960 qHD Super AMOLED
 * video-mode panel (Samsung Galaxy J2 Pro 2018 / SM-J250Y / j2y18lte).
 *
 * Derived from Samsung downstream dsi_panel_EA8061S_AMS498QV01_qHD_octa_video.dtsi
 * and msm8916-generated panel-samsung-ea8061v-ams497ee01.c.
 */

#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/regulator/consumer.h>

#include <video/mipi_display.h>

#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>
#include <drm/drm_probe_helper.h>

static bool bl_lpm = true;
module_param(bl_lpm, bool, 0644);
MODULE_PARM_DESC(bl_lpm, "Send backlight DCS commands in LP mode (default: true)");

static bool bl_long_f7 = true;
module_param(bl_long_f7, bool, 0644);
MODULE_PARM_DESC(bl_long_f7, "Send 0xF7 update as DCS Long Write 0x39 (default: true)");

struct ea8061s_ams498qv01 {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	struct regulator_bulk_data *supplies;
	struct gpio_desc *reset_gpio;
	bool prepared;
};

static const struct regulator_bulk_data ea8061s_ams498qv01_supplies[] = {
	{ .supply = "vdd3" },
	{ .supply = "vddio" },
};

/*
 * AID (AMOLED Impulse Driving) brightness table from
 * samsung,aid_tx_cmds_revA (5 nit .. 360 nit).
 */
static const u16 ea8061s_aid_table[] = {
	0x03b3, 0x03ac, 0x03a5, 0x039f, 0x0398, 0x0391, 0x038b, 0x0384,
	0x037f, 0x0376, 0x036f, 0x0369, 0x0360, 0x0355, 0x034e, 0x0345,
	0x033c, 0x032d, 0x0322, 0x0312, 0x0302, 0x02f8, 0x02e8, 0x02d8,
	0x02c5, 0x02b5, 0x02a5, 0x028d, 0x0276, 0x0260, 0x0250, 0x0230,
	0x0212, 0x01f4, 0x01d2, 0x01c3, 0x019c, 0x0174, 0x014f, 0x0122,
	0x00f0, 0x00bf, 0x0088, 0x0052, 0x000a,
};

/*
 * ELVSS second parameter (0xB6 0xCC <val>) matching ea8061s_aid_table
 * from samsung,elvss_tx_cmds_revA / samsung,elvss_map_table_revA.
 */
static const u8 ea8061s_elvss_table[] = {
	0x87, 0x87, 0x87, 0x87, 0x87, 0x87, 0x87, 0x87,
	0x87, 0x87, 0x87, 0x87, 0x87, 0x87, 0x87, 0x89,
	0x8b, 0x8d, 0x8f, 0x91, 0x93, 0x95, 0x95, 0x95,
	0x95, 0x95, 0x95, 0x95, 0x95, 0x95, 0x95, 0x95,
	0x95, 0x95, 0x95, 0x92, 0x92, 0x92, 0x91, 0x91,
	0x91, 0x90, 0x90, 0x8f, 0x87,
};

static void ea8061s_dcs_write_long_multi(struct mipi_dsi_multi_context *ctx,
					 const void *data, size_t len)
{
	struct mipi_dsi_device *dsi = ctx->dsi;
	struct mipi_dsi_msg msg = {
		.channel = dsi->channel,
		.type = MIPI_DSI_DCS_LONG_WRITE,
		.tx_buf = data,
		.tx_len = len,
	};
	ssize_t ret;

	if (ctx->accum_err)
		return;

	if (dsi->mode_flags & MIPI_DSI_MODE_LPM)
		msg.flags |= MIPI_DSI_MSG_USE_LPM;

	ret = dsi->host->ops->transfer(dsi->host, &msg);
	if (ret < 0) {
		ctx->accum_err = ret;
		dev_err(&dsi->dev, "sending long dcs data %*ph failed: %d\n",
			(int)len, data, ctx->accum_err);
	}
}

static inline
struct ea8061s_ams498qv01 *to_ea8061s_ams498qv01(struct drm_panel *panel)
{
	return container_of_const(panel, struct ea8061s_ams498qv01, panel);
}

static void ea8061s_ams498qv01_reset(struct ea8061s_ams498qv01 *ctx)
{
	/* panel-rst-seq = <1 20>, <0 20>, <1 20> + post-on-sleep 150ms */
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	msleep(20);
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	msleep(20);
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	msleep(150);
}

static int ea8061s_ams498qv01_on(struct ea8061s_ams498qv01 *ctx)
{
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi };
	int level = ctx->panel.backlight ? ctx->panel.backlight->props.brightness : 36;
	u16 aid;
	u8 elvss;

	if (level < 0)
		level = 0;
	if (level >= ARRAY_SIZE(ea8061s_aid_table))
		level = ARRAY_SIZE(ea8061s_aid_table) - 1;

	aid = ea8061s_aid_table[level];
	elvss = ea8061s_elvss_table[level];

	{
		const u8 ba_cmd[] = { 0xba, 0xc4 };
		const u8 aid_cmd[] = { 0xb2, 0x00, 0x00, aid >> 8, aid & 0xff };
		const u8 elvss_cmd[] = { 0xb6, 0xcc, elvss };
		const u8 upd_cmd[] = { 0xf7, 0x03 };

		/* TEST KEY Enable */
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x5a, 0x5a);
		/* Source Slew */
		ea8061s_dcs_write_long_multi(&dsi_ctx, ba_cmd, sizeof(ba_cmd));
		/* 360 nit 2.2 default Gamma */
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xca,
					     0x01, 0x00, 0x01, 0x00, 0x01, 0x00,
					     0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
					     0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
					     0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
					     0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
					     0x00, 0x00, 0x00);
		/* AID Setting */
		mipi_dsi_dcs_write_buffer_multi(&dsi_ctx, aid_cmd, sizeof(aid_cmd));
		/* ELVSS Setting */
		mipi_dsi_dcs_write_buffer_multi(&dsi_ctx, elvss_cmd, sizeof(elvss_cmd));
		/* Gamma, AID Update */
		ea8061s_dcs_write_long_multi(&dsi_ctx, upd_cmd, sizeof(upd_cmd));
		/* A-swire Setting */
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb8, 0x19, 0x00);

		/* Sleep Out and wait minimum 20ms */
		mipi_dsi_dcs_exit_sleep_mode_multi(&dsi_ctx);
		mipi_dsi_msleep(&dsi_ctx, 20);

		/* TEST KEY Disable and wait 120ms */
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0xa5, 0xa5);
		mipi_dsi_msleep(&dsi_ctx, 120);

		/* Display On */
		mipi_dsi_dcs_set_display_on_multi(&dsi_ctx);
	}

	return dsi_ctx.accum_err;
}

static int ea8061s_ams498qv01_off(struct ea8061s_ams498qv01 *ctx)
{
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi };

	mipi_dsi_dcs_set_display_off_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 20);
	mipi_dsi_dcs_enter_sleep_mode_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 100);

	return dsi_ctx.accum_err;
}

static int ea8061s_ams498qv01_prepare(struct drm_panel *panel)
{
	struct ea8061s_ams498qv01 *ctx = to_ea8061s_ams498qv01(panel);
	struct device *dev = &ctx->dsi->dev;
	int ret;

	ret = regulator_bulk_enable(ARRAY_SIZE(ea8061s_ams498qv01_supplies),
				    ctx->supplies);
	if (ret < 0) {
		dev_err(dev, "Failed to enable regulators: %d\n", ret);
		return ret;
	}

	ea8061s_ams498qv01_reset(ctx);

	ret = ea8061s_ams498qv01_on(ctx);
	if (ret < 0) {
		dev_err(dev, "Failed to initialize panel: %d\n", ret);
		gpiod_set_value_cansleep(ctx->reset_gpio, 1);
		regulator_bulk_disable(ARRAY_SIZE(ea8061s_ams498qv01_supplies),
				       ctx->supplies);
		return ret;
	}

	ctx->prepared = true;

	return 0;
}

static int ea8061s_ams498qv01_unprepare(struct drm_panel *panel)
{
	struct ea8061s_ams498qv01 *ctx = to_ea8061s_ams498qv01(panel);
	struct device *dev = &ctx->dsi->dev;
	int ret;

	ctx->prepared = false;

	ret = ea8061s_ams498qv01_off(ctx);
	if (ret < 0)
		dev_err(dev, "Failed to un-initialize panel: %d\n", ret);

	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	regulator_bulk_disable(ARRAY_SIZE(ea8061s_ams498qv01_supplies),
			       ctx->supplies);

	return 0;
}

static const struct drm_display_mode ea8061s_ams498qv01_mode = {
	.clock = (540 + 126 + 1 + 43) * (960 + 4 + 1 + 11) * 60 / 1000,
	.hdisplay = 540,
	.hsync_start = 540 + 126,
	.hsync_end = 540 + 126 + 1,
	.htotal = 540 + 126 + 1 + 43,
	.vdisplay = 960,
	.vsync_start = 960 + 4,
	.vsync_end = 960 + 4 + 1,
	.vtotal = 960 + 4 + 1 + 11,
	.width_mm = 62,
	.height_mm = 110,
	.type = DRM_MODE_TYPE_DRIVER,
};

static int ea8061s_ams498qv01_get_modes(struct drm_panel *panel,
					struct drm_connector *connector)
{
	return drm_connector_helper_get_modes_fixed(connector,
						    &ea8061s_ams498qv01_mode);
}

static const struct drm_panel_funcs ea8061s_ams498qv01_panel_funcs = {
	.prepare = ea8061s_ams498qv01_prepare,
	.unprepare = ea8061s_ams498qv01_unprepare,
	.get_modes = ea8061s_ams498qv01_get_modes,
};

static int ea8061s_ams498qv01_bl_update_status(struct backlight_device *bl)
{
	struct ea8061s_ams498qv01 *ctx = bl_get_data(bl);
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi };
	unsigned long saved_flags = ctx->dsi->mode_flags;
	int level = backlight_get_brightness(bl);
	u16 aid;
	u8 elvss;

	if (!ctx->prepared)
		return 0;

	if (level < 0)
		level = 0;
	if (level >= ARRAY_SIZE(ea8061s_aid_table))
		level = ARRAY_SIZE(ea8061s_aid_table) - 1;

	aid = ea8061s_aid_table[level];
	elvss = ea8061s_elvss_table[level];

	if (bl_lpm)
		ctx->dsi->mode_flags |= MIPI_DSI_MODE_LPM;
	else
		ctx->dsi->mode_flags &= ~MIPI_DSI_MODE_LPM;

	{
		const u8 aid_cmd[] = { 0xb2, 0x00, 0x00, aid >> 8, aid & 0xff };
		const u8 elvss_cmd[] = { 0xb6, 0xcc, elvss };
		const u8 upd_cmd[] = { 0xf7, 0x03 };

		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x5a, 0x5a);
		mipi_dsi_dcs_write_buffer_multi(&dsi_ctx, aid_cmd, sizeof(aid_cmd));
		mipi_dsi_dcs_write_buffer_multi(&dsi_ctx, elvss_cmd, sizeof(elvss_cmd));
		if (bl_long_f7)
			ea8061s_dcs_write_long_multi(&dsi_ctx, upd_cmd, sizeof(upd_cmd));
		else
			mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf7, 0x03);
		mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0xa5, 0xa5);
	}

	ctx->dsi->mode_flags = saved_flags;

	return dsi_ctx.accum_err;
}

static const struct backlight_ops ea8061s_ams498qv01_bl_ops = {
	.update_status = ea8061s_ams498qv01_bl_update_status,
};

static struct backlight_device *
ea8061s_ams498qv01_create_backlight(struct ea8061s_ams498qv01 *ctx)
{
	struct device *dev = &ctx->dsi->dev;
	const struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.scale = BACKLIGHT_SCALE_NON_LINEAR,
		.brightness = 36,
		.max_brightness = ARRAY_SIZE(ea8061s_aid_table) - 1,
	};

	return devm_backlight_device_register(dev, dev_name(dev), dev, ctx,
					      &ea8061s_ams498qv01_bl_ops,
					      &props);
}

static int ea8061s_ams498qv01_probe(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	struct ea8061s_ams498qv01 *ctx;
	int ret;

	ctx = devm_drm_panel_alloc(dev, struct ea8061s_ams498qv01, panel,
				   &ea8061s_ams498qv01_panel_funcs,
				   DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(ctx))
		return PTR_ERR(ctx);

	ret = devm_regulator_bulk_get_const(dev,
					    ARRAY_SIZE(ea8061s_ams498qv01_supplies),
					    ea8061s_ams498qv01_supplies,
					    &ctx->supplies);
	if (ret < 0)
		return ret;

	ctx->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(ctx->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->reset_gpio),
				     "Failed to get reset-gpios\n");

	ctx->dsi = dsi;
	mipi_dsi_set_drvdata(dsi, ctx);

	dsi->lanes = 2;
	dsi->format = MIPI_DSI_FMT_RGB888;
	dsi->mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST;

	ctx->panel.prepare_prev_first = true;

	ctx->panel.backlight = ea8061s_ams498qv01_create_backlight(ctx);
	if (IS_ERR(ctx->panel.backlight))
		return dev_err_probe(dev, PTR_ERR(ctx->panel.backlight),
				     "Failed to create backlight\n");

	drm_panel_add(&ctx->panel);

	ret = mipi_dsi_attach(dsi);
	if (ret < 0) {
		drm_panel_remove(&ctx->panel);
		return dev_err_probe(dev, ret, "Failed to attach to DSI host\n");
	}

	return 0;
}

static void ea8061s_ams498qv01_remove(struct mipi_dsi_device *dsi)
{
	struct ea8061s_ams498qv01 *ctx = mipi_dsi_get_drvdata(dsi);
	int ret;

	ret = mipi_dsi_detach(dsi);
	if (ret < 0)
		dev_err(&dsi->dev, "Failed to detach from DSI host: %d\n", ret);

	drm_panel_remove(&ctx->panel);
}

static const struct of_device_id ea8061s_ams498qv01_of_match[] = {
	{ .compatible = "samsung,ea8061s-ams498qv01" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, ea8061s_ams498qv01_of_match);

static struct mipi_dsi_driver ea8061s_ams498qv01_driver = {
	.probe = ea8061s_ams498qv01_probe,
	.remove = ea8061s_ams498qv01_remove,
	.driver = {
		.name = "panel-samsung-ea8061s-ams498qv01",
		.of_match_table = ea8061s_ams498qv01_of_match,
	},
};
module_mipi_dsi_driver(ea8061s_ams498qv01_driver);

MODULE_AUTHOR("Samsung J2Y Mainline Port");
MODULE_DESCRIPTION("DRM driver for Samsung EA8061S AMS498QV01 qHD Super AMOLED panel");
MODULE_LICENSE("GPL");

// SPDX-License-Identifier: GPL-2.0-only
/*
 * Silicon Mitus SM5703 Battery Fuel Gauge Driver (I2C @ 0x71)
 */

#include <linux/i2c.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/power_supply.h>

#define SM5703_FG_REG_DEVICE_ID		0x00
#define SM5703_FG_REG_SOC		0x05
#define SM5703_FG_REG_OCV		0x06
#define SM5703_FG_REG_VOLTAGE		0x07
#define SM5703_FG_REG_CURRENT		0x08
#define SM5703_FG_REG_TEMPERATURE	0x09

struct sm5703_fg {
	struct i2c_client *client;
	struct power_supply *psy;
};

static int sm5703_fg_read_word(struct i2c_client *client, u8 reg)
{
	return i2c_smbus_read_word_data(client, reg);
}

static int sm5703_fg_get_voltage_uv(struct i2c_client *client, u8 reg)
{
	int raw = sm5703_fg_read_word(client, reg);
	int mv;

	if (raw < 0)
		return raw;

	mv = ((raw & 0x0700) >> 8) * 1000 + (((raw & 0x00ff) * 1000) / 256);
	return mv * 1000;
}

static int sm5703_fg_get_current_ua(struct i2c_client *client, int *ua)
{
	int raw = sm5703_fg_read_word(client, SM5703_FG_REG_CURRENT);
	int ma;

	if (raw < 0)
		return raw;

	ma = ((raw & 0x0700) >> 8) * 1000 + (((raw & 0x00ff) * 1000) / 256);
	if (raw & 0x8000)
		ma = -ma;

	*ua = ma * 1000;
	return 0;
}

static int sm5703_fg_get_soc(struct i2c_client *client)
{
	int raw = sm5703_fg_read_word(client, SM5703_FG_REG_SOC);
	int soc;

	if (raw < 0)
		return raw;

	soc = (raw & 0xff00) >> 8;
	if (soc > 100)
		soc = 100;
	return soc;
}

static int sm5703_fg_get_temp(struct i2c_client *client, int *temp_out)
{
	int raw = sm5703_fg_read_word(client, SM5703_FG_REG_TEMPERATURE);
	int temp;

	if (raw < 0)
		return raw;

	temp = ((raw & 0x7f00) >> 8) * 10 + (((raw & 0x00ff) * 10) / 256);
	if (raw & 0x8000)
		temp = -temp;

	*temp_out = temp;
	return 0;
}

static enum power_supply_property sm5703_fg_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_OCV,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_TEMP,
};

static int sm5703_fg_get_property(struct power_supply *psy,
				  enum power_supply_property psp,
				  union power_supply_propval *val)
{
	struct sm5703_fg *fg = power_supply_get_drvdata(psy);
	int ret, cur, soc;

	switch (psp) {
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		return 0;
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		val->intval = POWER_SUPPLY_TECHNOLOGY_LION;
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		ret = sm5703_fg_get_voltage_uv(fg->client, SM5703_FG_REG_VOLTAGE);
		if (ret < 0)
			return ret;
		val->intval = ret;
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_OCV:
		ret = sm5703_fg_get_voltage_uv(fg->client, SM5703_FG_REG_OCV);
		if (ret < 0)
			return ret;
		val->intval = ret;
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		return sm5703_fg_get_current_ua(fg->client, &val->intval);
	case POWER_SUPPLY_PROP_CAPACITY:
		ret = sm5703_fg_get_soc(fg->client);
		if (ret < 0)
			return ret;
		val->intval = ret;
		return 0;
	case POWER_SUPPLY_PROP_TEMP:
		return sm5703_fg_get_temp(fg->client, &val->intval);
	case POWER_SUPPLY_PROP_STATUS:
		ret = sm5703_fg_get_current_ua(fg->client, &cur);
		if (ret < 0)
			return ret;
		soc = sm5703_fg_get_soc(fg->client);
		if (soc < 0)
			return soc;
		if (cur < 0)
			val->intval = POWER_SUPPLY_STATUS_DISCHARGING;
		else if (soc >= 100)
			val->intval = POWER_SUPPLY_STATUS_FULL;
		else if (cur > 0)
			val->intval = POWER_SUPPLY_STATUS_CHARGING;
		else
			val->intval = POWER_SUPPLY_STATUS_NOT_CHARGING;
		return 0;
	default:
		return -EINVAL;
	}
}

static const struct power_supply_desc sm5703_fg_desc = {
	.name		= "sm5703-battery",
	.type		= POWER_SUPPLY_TYPE_BATTERY,
	.properties	= sm5703_fg_props,
	.num_properties	= ARRAY_SIZE(sm5703_fg_props),
	.get_property	= sm5703_fg_get_property,
};

static int sm5703_fg_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct power_supply_config psy_cfg = {};
	struct sm5703_fg *fg;
	int dev_id;

	dev_id = sm5703_fg_read_word(client, SM5703_FG_REG_DEVICE_ID);
	if (dev_id < 0)
		return dev_err_probe(dev, dev_id, "Failed to read SM5703 FG ID\n");

	dev_info(dev, "Silicon Mitus SM5703 Fuel Gauge detected (id=0x%04x)\n", dev_id);

	fg = devm_kzalloc(dev, sizeof(*fg), GFP_KERNEL);
	if (!fg)
		return -ENOMEM;

	fg->client = client;
	psy_cfg.drv_data = fg;
	psy_cfg.fwnode = dev_fwnode(dev);

	fg->psy = devm_power_supply_register(dev, &sm5703_fg_desc, &psy_cfg);
	if (IS_ERR(fg->psy))
		return dev_err_probe(dev, PTR_ERR(fg->psy),
				     "Failed to register SM5703 battery supply\n");

	return 0;
}

static const struct of_device_id sm5703_fg_of_match[] = {
	{ .compatible = "siliconmitus,sm5703-fg" },
	{ }
};
MODULE_DEVICE_TABLE(of, sm5703_fg_of_match);

static struct i2c_driver sm5703_fg_driver = {
	.driver = {
		.name = "sm5703-fg",
		.of_match_table = sm5703_fg_of_match,
	},
	.probe = sm5703_fg_probe,
};
module_i2c_driver(sm5703_fg_driver);

MODULE_AUTHOR("Samsung J2Y Mainline Port");
MODULE_DESCRIPTION("Silicon Mitus SM5703 Battery Fuel Gauge Driver");
MODULE_LICENSE("GPL");

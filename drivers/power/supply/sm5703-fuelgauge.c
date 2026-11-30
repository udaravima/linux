// SPDX-License-Identifier: GPL-2.0-only
/* Read-only power-supply interface for the SM5703 fuel gauge. */
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>

#define SM5703_FG_SOC		0x05
#define SM5703_FG_VOLTAGE	0x07
#define SM5703_FG_TEMPERATURE	0x09
#define SM5703_FG_MAX_REGISTER	0x85

struct sm5703_fuelgauge {
	struct regmap *regmap;
	struct power_supply *psy;
};

static const struct regmap_config sm5703_fg_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = SM5703_FG_MAX_REGISTER,
	.cache_type = REGCACHE_NONE,
};

static int sm5703_fg_read_word(struct sm5703_fuelgauge *fg, u8 reg)
{
	u8 data[2];
	int ret;

	ret = regmap_bulk_read(fg->regmap, reg, data, sizeof(data));
	if (ret)
		return ret;

	return data[0] | (data[1] << 8);
}

static int sm5703_fg_get_property(struct power_supply *psy,
				  enum power_supply_property psp,
				  union power_supply_propval *val)
{
	struct sm5703_fuelgauge *fg = power_supply_get_drvdata(psy);
	int raw;

	switch (psp) {
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		val->intval = POWER_SUPPLY_TECHNOLOGY_LION;
		return 0;
	case POWER_SUPPLY_PROP_CAPACITY:
		raw = sm5703_fg_read_word(fg, SM5703_FG_SOC);
		if (raw < 0)
			return raw;
		val->intval = clamp(raw >> 8, 0, 100);
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		raw = sm5703_fg_read_word(fg, SM5703_FG_VOLTAGE);
		if (raw < 0)
			return raw;
		/* SM5703 voltage is a 1/256 mV fixed-point value. */
		val->intval = DIV_ROUND_CLOSEST_ULL((u64)raw * 1000000, 256);
		return 0;
	case POWER_SUPPLY_PROP_TEMP:
		raw = sm5703_fg_read_word(fg, SM5703_FG_TEMPERATURE);
		if (raw < 0)
			return raw;
		val->intval = DIV_ROUND_CLOSEST(sign_extend32(raw, 15) * 10, 256);
		return 0;
	default:
		return -EINVAL;
	}
}

static const enum power_supply_property sm5703_fg_properties[] = {
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_TEMP,
};

static int sm5703_fg_probe(struct i2c_client *client)
{
	struct power_supply_config psy_cfg = {
		.fwnode = dev_fwnode(&client->dev),
	};
	struct power_supply_desc *desc;
	struct sm5703_fuelgauge *fg;

	fg = devm_kzalloc(&client->dev, sizeof(*fg), GFP_KERNEL);
	if (!fg)
		return -ENOMEM;
	fg->regmap = devm_regmap_init_i2c(client, &sm5703_fg_regmap_config);
	if (IS_ERR(fg->regmap))
		return dev_err_probe(&client->dev, PTR_ERR(fg->regmap),
				     "failed to create fuel-gauge register map\n");
	i2c_set_clientdata(client, fg);

	desc = devm_kzalloc(&client->dev, sizeof(*desc), GFP_KERNEL);
	if (!desc)
		return -ENOMEM;
	desc->name = "sm5703-fuelgauge";
	desc->type = POWER_SUPPLY_TYPE_BATTERY;
	desc->properties = sm5703_fg_properties;
	desc->num_properties = ARRAY_SIZE(sm5703_fg_properties);
	desc->get_property = sm5703_fg_get_property;
	psy_cfg.drv_data = fg;
	fg->psy = devm_power_supply_register(&client->dev, desc, &psy_cfg);
	if (IS_ERR(fg->psy))
		return dev_err_probe(&client->dev, PTR_ERR(fg->psy),
				     "failed to register fuel-gauge power supply\n");

	return 0;
}

static const struct of_device_id sm5703_fg_of_match[] = {
	{ .compatible = "sm5703-fuelgauge,i2c" },
	{ .compatible = "siliconmitus,sm5703-fuelgauge" },
	{ }
};
MODULE_DEVICE_TABLE(of, sm5703_fg_of_match);

static const struct i2c_device_id sm5703_fg_id[] = {
	{ "sm5703-fuelgauge" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, sm5703_fg_id);

static struct i2c_driver sm5703_fg_driver = {
	.driver = {
		.name = "sm5703-fuelgauge",
		.of_match_table = sm5703_fg_of_match,
	},
	.probe = sm5703_fg_probe,
	.id_table = sm5703_fg_id,
};
module_i2c_driver(sm5703_fg_driver);

MODULE_DESCRIPTION("Silicon Mitus SM5703 fuel gauge power supply");
MODULE_LICENSE("GPL");

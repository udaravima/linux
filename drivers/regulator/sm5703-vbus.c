// SPDX-License-Identifier: GPL-2.0-only
/* SM5703 charger OTG boost output as a regulator. */

#include <linux/bitops.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/of_regulator.h>
#include <linux/regmap.h>

#define SM5703_CNTL		0x0c
#define SM5703_FLEDCNTL6	0x19
#define SM5703_OPERATION_MODE	GENMASK(2, 0)
#define SM5703_MODE_CHARGE_OFF	0x04
#define SM5703_MODE_OTG		0x07
#define SM5703_BSTOUT		GENMASK(3, 0)
#define SM5703_BSTOUT_5V	0x0a

struct sm5703_vbus {
	struct regmap *regmap;
	struct regulator_desc desc;
};

static int sm5703_vbus_enable(struct regulator_dev *rdev)
{
	struct sm5703_vbus *vbus = rdev_get_drvdata(rdev);
	int ret;

	ret = regmap_update_bits(vbus->regmap, SM5703_FLEDCNTL6,
				 SM5703_BSTOUT, SM5703_BSTOUT_5V);
	if (ret)
		return ret;

	ret = regmap_update_bits(vbus->regmap, SM5703_CNTL,
				 SM5703_OPERATION_MODE, SM5703_MODE_OTG);
	if (ret)
		regmap_update_bits(vbus->regmap, SM5703_CNTL,
				   SM5703_OPERATION_MODE, SM5703_MODE_CHARGE_OFF);

	return ret;
}

static int sm5703_vbus_disable(struct regulator_dev *rdev)
{
	struct sm5703_vbus *vbus = rdev_get_drvdata(rdev);

	/* Stop boost without unexpectedly starting battery charging. */
	return regmap_update_bits(vbus->regmap, SM5703_CNTL,
				  SM5703_OPERATION_MODE, SM5703_MODE_CHARGE_OFF);
}

static int sm5703_vbus_is_enabled(struct regulator_dev *rdev)
{
	struct sm5703_vbus *vbus = rdev_get_drvdata(rdev);
	unsigned int val;
	int ret;

	ret = regmap_read(vbus->regmap, SM5703_CNTL, &val);
	if (ret)
		return ret;

	return (val & SM5703_OPERATION_MODE) == SM5703_MODE_OTG;
}

static const struct regulator_ops sm5703_vbus_ops = {
	.enable = sm5703_vbus_enable,
	.disable = sm5703_vbus_disable,
	.is_enabled = sm5703_vbus_is_enabled,
	.list_voltage = regulator_list_voltage_linear,
};

static const struct regmap_config sm5703_vbus_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0x66,
};

static int sm5703_vbus_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct sm5703_vbus *vbus;
	struct regulator_config config = { };

	vbus = devm_kzalloc(dev, sizeof(*vbus), GFP_KERNEL);
	if (!vbus)
		return -ENOMEM;

	vbus->regmap = devm_regmap_init_i2c(client,
						   &sm5703_vbus_regmap_config);
	if (IS_ERR(vbus->regmap))
		return dev_err_probe(dev, PTR_ERR(vbus->regmap),
				     "failed to create register map\n");

	vbus->desc.name = "sm5703-vbus-boost";
	vbus->desc.of_match = "vbus";
	vbus->desc.regulators_node = "regulators";
	vbus->desc.type = REGULATOR_VOLTAGE;
	vbus->desc.owner = THIS_MODULE;
	vbus->desc.ops = &sm5703_vbus_ops;
	vbus->desc.n_voltages = 1;
	vbus->desc.min_uV = 5000000;
	vbus->desc.uV_step = 0;

	config.dev = dev;
	config.driver_data = vbus;
	config.of_node = dev->of_node;

	return PTR_ERR_OR_ZERO(devm_regulator_register(dev, &vbus->desc,
						       &config));
}

static const struct of_device_id sm5703_vbus_of_match[] = {
	{ .compatible = "siliconmitus,sm5703-otg-vbus" },
	{ }
};
MODULE_DEVICE_TABLE(of, sm5703_vbus_of_match);

static struct i2c_driver sm5703_vbus_driver = {
	.driver = {
		.name = "sm5703-vbus-regulator",
		.of_match_table = sm5703_vbus_of_match,
	},
	.probe = sm5703_vbus_probe,
};
module_i2c_driver(sm5703_vbus_driver);

MODULE_DESCRIPTION("SM5703 OTG VBUS boost regulator");
MODULE_LICENSE("GPL");

// SPDX-License-Identifier: GPL-2.0-only
#include <linux/mfd/sm5703.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/of_regulator.h>

static const unsigned int sm5703_ldo_voltages[] = {
	1500000, 1800000, 2600000, 2800000, 3000000, 3300000,
};

static const unsigned int sm5703_buck_voltages[] = {
	1000000, 1000000, 1000000, 1000000, 1000000, 1000000, 1000000, 1000000,
	1000000, 1000000, 1000000, 1100000, 1200000, 1300000, 1400000, 1500000,
	1600000, 1700000, 1800000, 1900000, 2000000, 2100000, 2200000, 2300000,
	2400000, 2500000, 2600000, 2700000, 2800000, 2900000, 3000000, 3000000,
};

static const struct regulator_ops sm5703_regulator_ops = {
	.enable = regulator_enable_regmap,
	.disable = regulator_disable_regmap,
	.is_enabled = regulator_is_enabled_regmap,
	.list_voltage = regulator_list_voltage_table,
	.get_voltage_sel = regulator_get_voltage_sel_regmap,
	.set_voltage_sel = regulator_set_voltage_sel_regmap,
};

static const struct regulator_ops sm5703_fixed_ops = {
	.enable = regulator_enable_regmap,
	.disable = regulator_disable_regmap,
	.is_enabled = regulator_is_enabled_regmap,
	.list_voltage = regulator_list_voltage_linear,
};

static int sm5703_vbus_enable(struct regulator_dev *rdev)
{
	struct sm5703 *sm5703 = rdev_get_drvdata(rdev);

	return sm5703_set_vbus_enabled(sm5703, true);
}

static int sm5703_vbus_disable(struct regulator_dev *rdev)
{
	struct sm5703 *sm5703 = rdev_get_drvdata(rdev);

	return sm5703_set_vbus_enabled(sm5703, false);
}

static int sm5703_vbus_is_enabled(struct regulator_dev *rdev)
{
	struct sm5703 *sm5703 = rdev_get_drvdata(rdev);
	unsigned int mode;
	int ret;

	ret = regmap_read(sm5703->regmap, SM5703_CNTL, &mode);
	if (ret)
		return ret;

	return (mode & SM5703_OPERATION_MODE_MASK) == SM5703_MODE_USB_OTG;
}

static const struct regulator_ops sm5703_vbus_ops = {
	.enable = sm5703_vbus_enable,
	.disable = sm5703_vbus_disable,
	.is_enabled = sm5703_vbus_is_enabled,
	.list_voltage = regulator_list_voltage_linear,
};

enum sm5703_regulator_id {
	SM5703_REG_BUCK,
	SM5703_REG_LDO1,
	SM5703_REG_LDO2,
	SM5703_REG_LDO3,
	SM5703_REG_USBLDO1,
	SM5703_REG_USBLDO2,
	SM5703_REG_VBUS,
	SM5703_REGULATOR_COUNT,
};

static const struct regulator_desc sm5703_regulators[SM5703_REGULATOR_COUNT] = {
	[SM5703_REG_BUCK] = {
		.name = "sm5703-buck", .of_match = "buck", .regulators_node = "regulators",
		.type = REGULATOR_VOLTAGE, .id = SM5703_REG_BUCK,
		.ops = &sm5703_regulator_ops, .n_voltages = ARRAY_SIZE(sm5703_buck_voltages),
		.volt_table = sm5703_buck_voltages, .vsel_reg = SM5703_BUCK,
		.vsel_mask = 0x1f, .enable_reg = SM5703_BUCK, .enable_mask = BIT(6),
		.owner = THIS_MODULE,
	},
	[SM5703_REG_LDO1] = {
		.name = "sm5703-ldo1", .of_match = "ldo1", .regulators_node = "regulators",
		.type = REGULATOR_VOLTAGE, .id = SM5703_REG_LDO1,
		.ops = &sm5703_regulator_ops, .n_voltages = ARRAY_SIZE(sm5703_ldo_voltages),
		.volt_table = sm5703_ldo_voltages, .vsel_reg = SM5703_LDO1,
		.vsel_mask = 0x07, .enable_reg = SM5703_LDO1, .enable_mask = BIT(3),
		.owner = THIS_MODULE,
	},
	[SM5703_REG_LDO2] = {
		.name = "sm5703-ldo2", .of_match = "ldo2", .regulators_node = "regulators",
		.type = REGULATOR_VOLTAGE, .id = SM5703_REG_LDO2,
		.ops = &sm5703_regulator_ops, .n_voltages = ARRAY_SIZE(sm5703_ldo_voltages),
		.volt_table = sm5703_ldo_voltages, .vsel_reg = SM5703_LDO2,
		.vsel_mask = 0x07, .enable_reg = SM5703_LDO2, .enable_mask = BIT(3),
		.owner = THIS_MODULE,
	},
	[SM5703_REG_LDO3] = {
		.name = "sm5703-ldo3", .of_match = "ldo3", .regulators_node = "regulators",
		.type = REGULATOR_VOLTAGE, .id = SM5703_REG_LDO3,
		.ops = &sm5703_regulator_ops, .n_voltages = ARRAY_SIZE(sm5703_ldo_voltages),
		.volt_table = sm5703_ldo_voltages, .vsel_reg = SM5703_LDO3,
		.vsel_mask = 0x07, .enable_reg = SM5703_LDO3, .enable_mask = BIT(3),
		.owner = THIS_MODULE,
	},
	[SM5703_REG_USBLDO1] = {
		.name = "sm5703-usbldo1", .of_match = "usbldo1", .regulators_node = "regulators",
		.type = REGULATOR_VOLTAGE, .id = SM5703_REG_USBLDO1,
		.ops = &sm5703_fixed_ops, .n_voltages = 1, .min_uV = 4800000, .uV_step = 0,
		.enable_reg = SM5703_LDO3, .enable_mask = BIT(6), .owner = THIS_MODULE,
	},
	[SM5703_REG_USBLDO2] = {
		.name = "sm5703-usbldo2", .of_match = "usbldo2", .regulators_node = "regulators",
		.type = REGULATOR_VOLTAGE, .id = SM5703_REG_USBLDO2,
		.ops = &sm5703_fixed_ops, .n_voltages = 1, .min_uV = 4800000, .uV_step = 0,
		.enable_reg = SM5703_LDO3, .enable_mask = BIT(7), .owner = THIS_MODULE,
	},
	[SM5703_REG_VBUS] = {
		.name = "sm5703-vbus", .of_match = "vbus", .regulators_node = "regulators",
		.type = REGULATOR_VOLTAGE, .id = SM5703_REG_VBUS,
		.ops = &sm5703_vbus_ops, .n_voltages = 1, .min_uV = 5000000, .uV_step = 0,
		.owner = THIS_MODULE,
	},
};

static int sm5703_regulator_probe(struct platform_device *pdev)
{
	struct sm5703 *sm5703 = sm5703_from_child(&pdev->dev);
	struct regulator_config config = {
		.dev = &pdev->dev,
		.regmap = sm5703->regmap,
		.of_node = pdev->dev.of_node,
	};
	struct regulator_dev *rdev;
	unsigned int i;

	platform_set_drvdata(pdev, sm5703);
	config.driver_data = sm5703;
	for (i = 0; i < ARRAY_SIZE(sm5703_regulators); i++) {
		rdev = devm_regulator_register(&pdev->dev, &sm5703_regulators[i], &config);
		if (IS_ERR(rdev))
			return dev_err_probe(&pdev->dev, PTR_ERR(rdev),
					     "failed to register regulator %s\n",
					     sm5703_regulators[i].name);
	}

	return 0;
}

static const struct of_device_id sm5703_regulator_of_match[] = {
	{ .compatible = "siliconmitus,sm5703-regulator" },
	{ }
};
MODULE_DEVICE_TABLE(of, sm5703_regulator_of_match);

static struct platform_driver sm5703_regulator_driver = {
	.probe = sm5703_regulator_probe,
	.driver = {
		.name = "sm5703-regulator",
		.of_match_table = sm5703_regulator_of_match,
	},
};
module_platform_driver(sm5703_regulator_driver);

MODULE_DESCRIPTION("Silicon Mitus SM5703 regulators");
MODULE_LICENSE("GPL");

// SPDX-License-Identifier: GPL-2.0-only
/*
 * Silicon Mitus SM5703 PMIC Regulator Driver (I2C @ 0x49)
 * Supports USBLDO1, USBLDO2, LDO1, LDO2, LDO3, and BUCK regulators.
 */

#include <linux/i2c.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/of_regulator.h>

#define SM5703_REG_CNTL			0x0c
#define SM5703_REG_LDOOUT1CNTL		0x1a
#define SM5703_REG_LDOOUT2CNTL		0x1b
#define SM5703_REG_LDOOUT3CNTL		0x1c
#define SM5703_REG_BUCKCNTL		0x1d
#define SM5703_REG_DEVICE_ID		0x1e

#define SM5703_USBLDO1_EN_MASK		BIT(6)
#define SM5703_USBLDO2_EN_MASK		BIT(7)
#define SM5703_LDO_EN_MASK		BIT(3)
#define SM5703_LDO_VSEL_MASK		0x07
#define SM5703_BUCK_EN_MASK		BIT(6)
#define SM5703_BUCK_VSEL_MASK		0x1f

enum sm5703_regulators {
	SM5703_USBLDO1,
	SM5703_USBLDO2,
	SM5703_LDO1,
	SM5703_LDO2,
	SM5703_LDO3,
	SM5703_BUCK,
	SM5703_MAX_REGULATORS,
};

static const unsigned int sm5703_ldo_voltages[] = {
	1500000, 1800000, 2600000, 2800000,
	3000000, 3300000, 3300000, 3300000,
};

static const unsigned int sm5703_buck_voltages[] = {
	1000000, 1000000, 1000000, 1000000, 1000000, 1000000, 1000000, 1000000,
	1000000, 1000000, 1000000, 1100000, 1200000, 1300000, 1400000, 1500000,
	1600000, 1700000, 1800000, 1900000, 2000000, 2100000, 2200000, 2300000,
	2400000, 2500000, 2600000, 2700000, 2800000, 2900000, 3000000, 3000000,
};

static const struct regulator_ops sm5703_fixed_ops = {
	.enable		= regulator_enable_regmap,
	.disable	= regulator_disable_regmap,
	.is_enabled	= regulator_is_enabled_regmap,
};

static const struct regulator_ops sm5703_volt_ops = {
	.list_voltage		= regulator_list_voltage_table,
	.map_voltage		= regulator_map_voltage_ascend,
	.get_voltage_sel	= regulator_get_voltage_sel_regmap,
	.set_voltage_sel	= regulator_set_voltage_sel_regmap,
	.enable			= regulator_enable_regmap,
	.disable		= regulator_disable_regmap,
	.is_enabled		= regulator_is_enabled_regmap,
};

static const struct regulator_desc sm5703_regulators_desc[SM5703_MAX_REGULATORS] = {
	[SM5703_USBLDO1] = {
		.name = "usbldo1",
		.of_match = of_match_ptr("usbldo1"),
		.regulators_node = of_match_ptr("regulators"),
		.id = SM5703_USBLDO1,
		.ops = &sm5703_fixed_ops,
		.type = REGULATOR_VOLTAGE,
		.n_voltages = 1,
		.fixed_uV = 4800000,
		.enable_reg = SM5703_REG_CNTL,
		.enable_mask = SM5703_USBLDO1_EN_MASK,
		.owner = THIS_MODULE,
	},
	[SM5703_USBLDO2] = {
		.name = "usbldo2",
		.of_match = of_match_ptr("usbldo2"),
		.regulators_node = of_match_ptr("regulators"),
		.id = SM5703_USBLDO2,
		.ops = &sm5703_fixed_ops,
		.type = REGULATOR_VOLTAGE,
		.n_voltages = 1,
		.fixed_uV = 4800000,
		.enable_reg = SM5703_REG_CNTL,
		.enable_mask = SM5703_USBLDO2_EN_MASK,
		.owner = THIS_MODULE,
	},
	[SM5703_LDO1] = {
		.name = "ldo1",
		.of_match = of_match_ptr("ldo1"),
		.regulators_node = of_match_ptr("regulators"),
		.id = SM5703_LDO1,
		.ops = &sm5703_volt_ops,
		.type = REGULATOR_VOLTAGE,
		.volt_table = sm5703_ldo_voltages,
		.n_voltages = ARRAY_SIZE(sm5703_ldo_voltages),
		.vsel_reg = SM5703_REG_LDOOUT1CNTL,
		.vsel_mask = SM5703_LDO_VSEL_MASK,
		.enable_reg = SM5703_REG_LDOOUT1CNTL,
		.enable_mask = SM5703_LDO_EN_MASK,
		.owner = THIS_MODULE,
	},
	[SM5703_LDO2] = {
		.name = "ldo2",
		.of_match = of_match_ptr("ldo2"),
		.regulators_node = of_match_ptr("regulators"),
		.id = SM5703_LDO2,
		.ops = &sm5703_volt_ops,
		.type = REGULATOR_VOLTAGE,
		.volt_table = sm5703_ldo_voltages,
		.n_voltages = ARRAY_SIZE(sm5703_ldo_voltages),
		.vsel_reg = SM5703_REG_LDOOUT2CNTL,
		.vsel_mask = SM5703_LDO_VSEL_MASK,
		.enable_reg = SM5703_REG_LDOOUT2CNTL,
		.enable_mask = SM5703_LDO_EN_MASK,
		.owner = THIS_MODULE,
	},
	[SM5703_LDO3] = {
		.name = "ldo3",
		.of_match = of_match_ptr("ldo3"),
		.regulators_node = of_match_ptr("regulators"),
		.id = SM5703_LDO3,
		.ops = &sm5703_volt_ops,
		.type = REGULATOR_VOLTAGE,
		.volt_table = sm5703_ldo_voltages,
		.n_voltages = ARRAY_SIZE(sm5703_ldo_voltages),
		.vsel_reg = SM5703_REG_LDOOUT3CNTL,
		.vsel_mask = SM5703_LDO_VSEL_MASK,
		.enable_reg = SM5703_REG_LDOOUT3CNTL,
		.enable_mask = SM5703_LDO_EN_MASK,
		.owner = THIS_MODULE,
	},
	[SM5703_BUCK] = {
		.name = "buck",
		.of_match = of_match_ptr("buck"),
		.regulators_node = of_match_ptr("regulators"),
		.id = SM5703_BUCK,
		.ops = &sm5703_volt_ops,
		.type = REGULATOR_VOLTAGE,
		.volt_table = sm5703_buck_voltages,
		.n_voltages = ARRAY_SIZE(sm5703_buck_voltages),
		.vsel_reg = SM5703_REG_BUCKCNTL,
		.vsel_mask = SM5703_BUCK_VSEL_MASK,
		.enable_reg = SM5703_REG_BUCKCNTL,
		.enable_mask = SM5703_BUCK_EN_MASK,
		.owner = THIS_MODULE,
	},
};

static const struct regmap_config sm5703_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0x70,
};

static int sm5703_regulator_probe(struct i2c_client *i2c)
{
	struct device *dev = &i2c->dev;
	struct regulator_config config = {};
	struct regmap *regmap;
	unsigned int dev_id = 0;
	int i, ret;

	regmap = devm_regmap_init_i2c(i2c, &sm5703_regmap_config);
	if (IS_ERR(regmap))
		return dev_err_probe(dev, PTR_ERR(regmap),
				     "Failed to initialize SM5703 regmap\n");

	ret = regmap_read(regmap, SM5703_REG_DEVICE_ID, &dev_id);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to read SM5703 device ID\n");

	dev_info(dev, "Silicon Mitus SM5703 PMIC detected (id=0x%02x)\n", dev_id);

	config.dev = dev;
	config.regmap = regmap;

	for (i = 0; i < SM5703_MAX_REGULATORS; i++) {
		struct regulator_dev *rdev;

		rdev = devm_regulator_register(dev, &sm5703_regulators_desc[i],
					       &config);
		if (IS_ERR(rdev))
			return dev_err_probe(dev, PTR_ERR(rdev),
					     "Failed to register regulator %s\n",
					     sm5703_regulators_desc[i].name);
	}

	return 0;
}

static const struct of_device_id sm5703_of_match[] = {
	{ .compatible = "siliconmitus,sm5703" },
	{ }
};
MODULE_DEVICE_TABLE(of, sm5703_of_match);

static struct i2c_driver sm5703_regulator_driver = {
	.driver = {
		.name = "sm5703-regulator",
		.of_match_table = sm5703_of_match,
	},
	.probe = sm5703_regulator_probe,
};
module_i2c_driver(sm5703_regulator_driver);

MODULE_AUTHOR("Samsung J2Y Mainline Port");
MODULE_DESCRIPTION("Silicon Mitus SM5703 PMIC Regulator Driver");
MODULE_LICENSE("GPL");

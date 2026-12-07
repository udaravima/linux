// SPDX-License-Identifier: GPL-2.0-only
/*
 * Silicon Mitus SM5703 PMIC Regulator Driver (I2C @ 0x49)
 * Supports USBLDO1, USBLDO2, LDO1, LDO2, LDO3, BUCK, and 5V OTG VBUS boost.
 */

#include <linux/i2c.h>
#include <linux/leds.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/of_regulator.h>

#define SM5703_REG_CNTL			0x0c
#define SM5703_REG_FLEDCNTL1		0x14
#define SM5703_REG_FLEDCNTL4		0x17
#define SM5703_REG_FLEDCNTL6		0x19
#define SM5703_REG_LDOOUT1CNTL		0x1a
#define SM5703_REG_LDOOUT2CNTL		0x1b
#define SM5703_REG_LDOOUT3CNTL		0x1c
#define SM5703_REG_BUCKCNTL		0x1d
#define SM5703_REG_DEVICE_ID		0x1e
#define SM5703_REG_OTGCURRENTCNTL	0x60
#define SM5703_REG_STATUS5		0x6b

#define SM5703_OPMODE_MASK		0x07
#define SM5703_OPMODE_CHARGING_ON	0x05
#define SM5703_OPMODE_FLASH_BOOST	0x06
#define SM5703_OPMODE_USB_OTG		0x07
#define SM5703_FLEDEN_MASK		0x03
#define SM5703_FLEDEN_DISABLE		0x00
#define SM5703_FLEDEN_MOVIE_MODE	0x01
#define SM5703_IMLED_MASK		0x1f
#define SM5703_BSTOUT_MASK		0x0f
#define SM5703_BSTOUT_4P5		0x05
#define SM5703_BSTOUT_5P0		0x0a
#define SM5703_OTGCURRENT_MASK		0x03
#define SM5703_OTGCURRENT_0P5A		0x00
#define SM5703_OTGCURRENT_0P9A		0x02
#define SM5703_STATUS5_VBUSOK		BIT(5)
#define SM5703_TORCH_MAX_LEVEL		12 /* 130 mA (10 + 12*10 mA) */

#define SM5703_USBLDO1_EN_MASK		BIT(6)
#define SM5703_USBLDO2_EN_MASK		BIT(7)
#define SM5703_LDO_EN_MASK		BIT(3)
#define SM5703_LDO_VSEL_MASK		0x07
#define SM5703_BUCK_EN_MASK		BIT(6)
#define SM5703_BUCK_VSEL_MASK		0x1f

struct sm5703_data {
	struct regmap *regmap;
	struct mutex mode_lock;
	struct led_classdev torch_cdev;
	bool vbus_enabled;
	bool torch_on;
};

enum sm5703_regulators {
	SM5703_USBLDO1,
	SM5703_USBLDO2,
	SM5703_LDO1,
	SM5703_LDO2,
	SM5703_LDO3,
	SM5703_BUCK,
	SM5703_VBUS,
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

static int sm5703_vbus_enable(struct regulator_dev *rdev)
{
	struct sm5703_data *sm = rdev_get_drvdata(rdev);
	int ret;

	mutex_lock(&sm->mode_lock);

	ret = regmap_update_bits(sm->regmap, SM5703_REG_OTGCURRENTCNTL,
				 SM5703_OTGCURRENT_MASK, SM5703_OTGCURRENT_0P9A);
	if (ret)
		goto out_unlock;

	ret = regmap_update_bits(sm->regmap, SM5703_REG_FLEDCNTL6,
				 SM5703_BSTOUT_MASK, SM5703_BSTOUT_5P0);
	if (ret)
		goto out_unlock;

	ret = regmap_update_bits(sm->regmap, SM5703_REG_CNTL,
				 SM5703_OPMODE_MASK, SM5703_OPMODE_USB_OTG);
	if (!ret)
		sm->vbus_enabled = true;

out_unlock:
	mutex_unlock(&sm->mode_lock);
	return ret;
}

static int sm5703_vbus_disable(struct regulator_dev *rdev)
{
	struct sm5703_data *sm = rdev_get_drvdata(rdev);
	unsigned int opmode;
	int ret;

	mutex_lock(&sm->mode_lock);

	sm->vbus_enabled = false;
	opmode = sm->torch_on ? SM5703_OPMODE_FLASH_BOOST :
				SM5703_OPMODE_CHARGING_ON;

	ret = regmap_update_bits(sm->regmap, SM5703_REG_OTGCURRENTCNTL,
				 SM5703_OTGCURRENT_MASK, SM5703_OTGCURRENT_0P5A);
	if (ret)
		goto out_unlock;

	ret = regmap_update_bits(sm->regmap, SM5703_REG_FLEDCNTL6,
				 SM5703_BSTOUT_MASK, SM5703_BSTOUT_4P5);
	if (ret)
		goto out_unlock;

	ret = regmap_update_bits(sm->regmap, SM5703_REG_CNTL,
				 SM5703_OPMODE_MASK, opmode);

out_unlock:
	mutex_unlock(&sm->mode_lock);
	return ret;
}

static int sm5703_vbus_is_enabled(struct regulator_dev *rdev)
{
	struct sm5703_data *sm = rdev_get_drvdata(rdev);
	unsigned int val = 0;
	int ret;

	ret = regmap_read(sm->regmap, SM5703_REG_CNTL, &val);
	if (ret)
		return ret;

	return (val & SM5703_OPMODE_MASK) == SM5703_OPMODE_USB_OTG;
}

static const struct regulator_ops sm5703_vbus_ops = {
	.enable		= sm5703_vbus_enable,
	.disable	= sm5703_vbus_disable,
	.is_enabled	= sm5703_vbus_is_enabled,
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
	[SM5703_VBUS] = {
		.name = "vbus",
		.of_match = of_match_ptr("vbus"),
		.regulators_node = of_match_ptr("regulators"),
		.id = SM5703_VBUS,
		.ops = &sm5703_vbus_ops,
		.type = REGULATOR_VOLTAGE,
		.n_voltages = 1,
		.fixed_uV = 5000000,
		.owner = THIS_MODULE,
	},
};

static const struct regmap_config sm5703_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0x70,
};

static int sm5703_torch_brightness_set(struct led_classdev *cdev,
				       enum led_brightness brightness)
{
	struct sm5703_data *sm = container_of(cdev, struct sm5703_data, torch_cdev);
	unsigned int status5 = 0;
	bool vbus_ok;
	int ret;

	mutex_lock(&sm->mode_lock);

	ret = regmap_read(sm->regmap, SM5703_REG_STATUS5, &status5);
	if (ret)
		goto out_unlock;

	vbus_ok = !!(status5 & SM5703_STATUS5_VBUSOK);

	if (brightness == LED_OFF) {
		sm->torch_on = false;

		ret = regmap_update_bits(sm->regmap, SM5703_REG_FLEDCNTL1,
					 SM5703_FLEDEN_MASK, SM5703_FLEDEN_DISABLE);
		if (ret)
			goto out_unlock;

		if (!sm->vbus_enabled)
			ret = regmap_update_bits(sm->regmap, SM5703_REG_CNTL,
						 SM5703_OPMODE_MASK,
						 SM5703_OPMODE_CHARGING_ON);
	} else {
		unsigned int sel = min_t(unsigned int, brightness, SM5703_TORCH_MAX_LEVEL);

		if (!sm->vbus_enabled) {
			ret = regmap_update_bits(sm->regmap, SM5703_REG_OTGCURRENTCNTL,
						 SM5703_OTGCURRENT_MASK,
						 vbus_ok ? SM5703_OTGCURRENT_0P9A :
							   SM5703_OTGCURRENT_0P5A);
			if (ret)
				goto out_unlock;

			ret = regmap_update_bits(sm->regmap, SM5703_REG_FLEDCNTL6,
						 SM5703_BSTOUT_MASK, SM5703_BSTOUT_4P5);
			if (ret)
				goto out_unlock;

			ret = regmap_update_bits(sm->regmap, SM5703_REG_CNTL,
						 SM5703_OPMODE_MASK,
						 vbus_ok ? SM5703_OPMODE_CHARGING_ON :
							   SM5703_OPMODE_FLASH_BOOST);
			if (ret)
				goto out_unlock;
		}

		ret = regmap_update_bits(sm->regmap, SM5703_REG_FLEDCNTL4,
					 SM5703_IMLED_MASK, sel);
		if (ret)
			goto out_unlock;

		ret = regmap_update_bits(sm->regmap, SM5703_REG_FLEDCNTL1,
					 SM5703_FLEDEN_MASK, SM5703_FLEDEN_MOVIE_MODE);
		if (!ret)
			sm->torch_on = true;
	}

out_unlock:
	mutex_unlock(&sm->mode_lock);
	return ret;
}

static int sm5703_regulator_probe(struct i2c_client *i2c)
{
	struct device *dev = &i2c->dev;
	struct regulator_config config = {};
	struct sm5703_data *sm;
	struct regmap *regmap;
	unsigned int dev_id = 0;
	int i, ret;

	sm = devm_kzalloc(dev, sizeof(*sm), GFP_KERNEL);
	if (!sm)
		return -ENOMEM;

	regmap = devm_regmap_init_i2c(i2c, &sm5703_regmap_config);
	if (IS_ERR(regmap))
		return dev_err_probe(dev, PTR_ERR(regmap),
				     "Failed to initialize SM5703 regmap\n");

	sm->regmap = regmap;
	mutex_init(&sm->mode_lock);

	ret = regmap_read(regmap, SM5703_REG_DEVICE_ID, &dev_id);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to read SM5703 device ID\n");

	dev_info(dev, "Silicon Mitus SM5703 PMIC detected (id=0x%02x)\n", dev_id);

	config.dev = dev;
	config.regmap = regmap;
	config.driver_data = sm;

	for (i = 0; i < SM5703_MAX_REGULATORS; i++) {
		struct regulator_dev *rdev;

		rdev = devm_regulator_register(dev, &sm5703_regulators_desc[i],
					       &config);
		if (IS_ERR(rdev))
			return dev_err_probe(dev, PTR_ERR(rdev),
					     "Failed to register regulator %s\n",
					     sm5703_regulators_desc[i].name);
	}

	sm->torch_cdev.name = "white:torch";
	sm->torch_cdev.max_brightness = SM5703_TORCH_MAX_LEVEL;
	sm->torch_cdev.brightness_set_blocking = sm5703_torch_brightness_set;
	ret = devm_led_classdev_register(dev, &sm->torch_cdev);
	if (ret)
		dev_warn(dev, "Failed to register SM5703 rear torch LED: %d\n", ret);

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

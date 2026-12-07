// SPDX-License-Identifier: GPL-2.0-only
/*
 * Silicon Mitus SM5703 PMIC Regulator, Torch LED, VBUS Boost & Charger Driver (I2C @ 0x49)
 * Supports USBLDO1, USBLDO2, LDO1, LDO2, LDO3, BUCK, 5V OTG VBUS boost,
 * rear torch LED, and charger power_supply with charge-control-limit.
 */

#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/leds.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/of_regulator.h>

#define SM5703_REG_STATUS3		0x0a
#define SM5703_REG_CNTL			0x0c
#define SM5703_REG_VBUSCNTL		0x0d
#define SM5703_REG_CHGCNTL2		0x0f
#define SM5703_REG_CHGCNTL3		0x10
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

#define SM5703_STATUS3_CHGON		BIT(0)
#define SM5703_STATUS3_TOPOFF		BIT(2)
#define SM5703_STATUS3_DONE		BIT(3)
#define SM5703_OPMODE_MASK		0x07
#define SM5703_OPMODE_CHARGING_OFF	0x04
#define SM5703_OPMODE_CHARGING_ON	0x05
#define SM5703_OPMODE_FLASH_BOOST	0x06
#define SM5703_OPMODE_USB_OTG		0x07
#define SM5703_VBUS_CURRENT_MASK	0x3f
#define SM5703_FASTCHG_CURRENT_MASK	0x3f
#define SM5703_FLOAT_VOLTAGE_MASK	0x1f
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
#define SM5703_STATUS5_VBUSOVP		BIT(7)
#define SM5703_STATUS5_VBUSUVLO		BIT(6)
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
	struct gpio_desc *chg_en_gpio;
	struct mutex mode_lock;
	struct led_classdev torch_cdev;
	struct power_supply *chg_psy;
	bool vbus_enabled;
	bool torch_on;
	bool charge_enabled;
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

static int sm5703_vbus_online(struct sm5703_data *sm)
{
	unsigned int status5 = 0;
	int ret;

	ret = regmap_read(sm->regmap, SM5703_REG_STATUS5, &status5);
	if (ret)
		return ret;

	return !!(status5 & SM5703_STATUS5_VBUSOK) &&
	       !(status5 & (SM5703_STATUS5_VBUSOVP | SM5703_STATUS5_VBUSUVLO));
}

static int sm5703_update_opmode_locked(struct sm5703_data *sm)
{
	unsigned int otg_cur = SM5703_OTGCURRENT_0P5A;
	unsigned int bstout = SM5703_BSTOUT_4P5;
	unsigned int opmode;
	bool chg_pin_active;
	int ret;

	if (sm->vbus_enabled) {
		otg_cur = SM5703_OTGCURRENT_0P9A;
		bstout = SM5703_BSTOUT_5P0;
		opmode = SM5703_OPMODE_USB_OTG;
		chg_pin_active = false;
	} else if (sm->torch_on) {
		int vbus_ok = sm5703_vbus_online(sm);

		if (vbus_ok < 0)
			return vbus_ok;

		otg_cur = vbus_ok ? SM5703_OTGCURRENT_0P9A :
				    SM5703_OTGCURRENT_0P5A;
		if (vbus_ok) {
			opmode = sm->charge_enabled ? SM5703_OPMODE_CHARGING_ON :
						      SM5703_OPMODE_CHARGING_OFF;
			chg_pin_active = sm->charge_enabled;
		} else {
			opmode = SM5703_OPMODE_FLASH_BOOST;
			chg_pin_active = false;
		}
	} else {
		opmode = sm->charge_enabled ? SM5703_OPMODE_CHARGING_ON :
					      SM5703_OPMODE_CHARGING_OFF;
		chg_pin_active = sm->charge_enabled;
	}

	ret = regmap_update_bits(sm->regmap, SM5703_REG_OTGCURRENTCNTL,
				 SM5703_OTGCURRENT_MASK, otg_cur);
	if (ret)
		return ret;

	ret = regmap_update_bits(sm->regmap, SM5703_REG_FLEDCNTL6,
				 SM5703_BSTOUT_MASK, bstout);
	if (ret)
		return ret;

	ret = regmap_update_bits(sm->regmap, SM5703_REG_CNTL,
				 SM5703_OPMODE_MASK, opmode);
	if (ret)
		return ret;

	if (sm->chg_en_gpio)
		gpiod_set_value_cansleep(sm->chg_en_gpio, chg_pin_active);

	return 0;
}

static int sm5703_vbus_enable(struct regulator_dev *rdev)
{
	struct sm5703_data *sm = rdev_get_drvdata(rdev);
	int ret;

	mutex_lock(&sm->mode_lock);
	sm->vbus_enabled = true;
	ret = sm5703_update_opmode_locked(sm);
	if (ret)
		sm->vbus_enabled = false;
	mutex_unlock(&sm->mode_lock);

	return ret;
}

static int sm5703_vbus_disable(struct regulator_dev *rdev)
{
	struct sm5703_data *sm = rdev_get_drvdata(rdev);
	int ret;

	mutex_lock(&sm->mode_lock);
	sm->vbus_enabled = false;
	ret = sm5703_update_opmode_locked(sm);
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
	int ret;

	mutex_lock(&sm->mode_lock);

	if (brightness == LED_OFF) {
		sm->torch_on = false;

		ret = regmap_update_bits(sm->regmap, SM5703_REG_FLEDCNTL1,
					 SM5703_FLEDEN_MASK, SM5703_FLEDEN_DISABLE);
		if (ret)
			goto out_unlock;

		ret = sm5703_update_opmode_locked(sm);
	} else {
		unsigned int sel = min_t(unsigned int, brightness, SM5703_TORCH_MAX_LEVEL);

		sm->torch_on = true;
		ret = sm5703_update_opmode_locked(sm);
		if (ret) {
			sm->torch_on = false;
			goto out_unlock;
		}

		ret = regmap_update_bits(sm->regmap, SM5703_REG_FLEDCNTL4,
					 SM5703_IMLED_MASK, sel);
		if (ret)
			goto out_unlock;

		ret = regmap_update_bits(sm->regmap, SM5703_REG_FLEDCNTL1,
					 SM5703_FLEDEN_MASK, SM5703_FLEDEN_MOVIE_MODE);
	}

out_unlock:
	mutex_unlock(&sm->mode_lock);
	return ret;
}

static enum power_supply_property sm5703_charger_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT_MAX,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX,
};

static int sm5703_charger_get_property(struct power_supply *psy,
				       enum power_supply_property psp,
				       union power_supply_propval *val)
{
	struct sm5703_data *sm = power_supply_get_drvdata(psy);
	unsigned int reg = 0;
	int ret, online;

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		ret = sm5703_vbus_online(sm);
		if (ret < 0)
			return ret;
		val->intval = ret;
		return 0;
	case POWER_SUPPLY_PROP_STATUS:
		online = sm5703_vbus_online(sm);
		if (online < 0)
			return online;
		if (!online) {
			val->intval = POWER_SUPPLY_STATUS_DISCHARGING;
			return 0;
		}
		ret = regmap_read(sm->regmap, SM5703_REG_STATUS3, &reg);
		if (ret)
			return ret;
		if (reg & (SM5703_STATUS3_DONE | SM5703_STATUS3_TOPOFF))
			val->intval = POWER_SUPPLY_STATUS_FULL;
		else if ((reg & SM5703_STATUS3_CHGON) && sm->charge_enabled)
			val->intval = POWER_SUPPLY_STATUS_CHARGING;
		else
			val->intval = POWER_SUPPLY_STATUS_NOT_CHARGING;
		return 0;
	case POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT:
		val->intval = !sm->charge_enabled;
		return 0;
	case POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT_MAX:
		val->intval = 1;
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		ret = regmap_read(sm->regmap, SM5703_REG_VBUSCNTL, &reg);
		if (ret)
			return ret;
		val->intval = 100000 + (reg & SM5703_VBUS_CURRENT_MASK) * 50000;
		return 0;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX:
		ret = regmap_read(sm->regmap, SM5703_REG_CHGCNTL2, &reg);
		if (ret)
			return ret;
		val->intval = 100000 + (reg & SM5703_FASTCHG_CURRENT_MASK) * 50000;
		return 0;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX:
		ret = regmap_read(sm->regmap, SM5703_REG_CHGCNTL3, &reg);
		if (ret)
			return ret;
		val->intval = 4120000 + (reg & SM5703_FLOAT_VOLTAGE_MASK) * 10000;
		return 0;
	default:
		return -EINVAL;
	}
}

static int sm5703_charger_set_property(struct power_supply *psy,
				       enum power_supply_property psp,
				       const union power_supply_propval *val)
{
	struct sm5703_data *sm = power_supply_get_drvdata(psy);
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT:
		if (val->intval < 0 || val->intval > 1)
			return -EINVAL;
		mutex_lock(&sm->mode_lock);
		sm->charge_enabled = !val->intval;
		ret = sm5703_update_opmode_locked(sm);
		mutex_unlock(&sm->mode_lock);
		break;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		if (val->intval < 100000 || val->intval > 3250000)
			return -EINVAL;
		ret = regmap_update_bits(sm->regmap, SM5703_REG_VBUSCNTL,
					 SM5703_VBUS_CURRENT_MASK,
					 (val->intval / 1000 - 100) / 50);
		break;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX:
		if (val->intval < 100000 || val->intval > 2500000)
			return -EINVAL;
		ret = regmap_update_bits(sm->regmap, SM5703_REG_CHGCNTL2,
					 SM5703_FASTCHG_CURRENT_MASK,
					 (val->intval / 1000 - 100) / 50);
		break;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX:
		if (val->intval < 4120000 || val->intval > 4430000)
			return -EINVAL;
		ret = regmap_update_bits(sm->regmap, SM5703_REG_CHGCNTL3,
					 SM5703_FLOAT_VOLTAGE_MASK,
					 (val->intval / 1000 - 4120) / 10);
		break;
	default:
		return -EINVAL;
	}

	if (!ret)
		power_supply_changed(psy);
	return ret;
}

static int sm5703_charger_property_is_writeable(struct power_supply *psy,
						enum power_supply_property psp)
{
	switch (psp) {
	case POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT:
	case POWER_SUPPLY_PROP_CURRENT_MAX:
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX:
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX:
		return 1;
	default:
		return 0;
	}
}

static const struct power_supply_desc sm5703_charger_desc = {
	.name = "sm5703-charger",
	.type = POWER_SUPPLY_TYPE_USB,
	.properties = sm5703_charger_props,
	.num_properties = ARRAY_SIZE(sm5703_charger_props),
	.get_property = sm5703_charger_get_property,
	.set_property = sm5703_charger_set_property,
	.property_is_writeable = sm5703_charger_property_is_writeable,
};

static int sm5703_regulator_probe(struct i2c_client *i2c)
{
	struct device *dev = &i2c->dev;
	struct power_supply_config psy_cfg = {};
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

	sm->chg_en_gpio = devm_gpiod_get_optional(dev, "charge-enable",
						  GPIOD_OUT_HIGH);
	if (IS_ERR(sm->chg_en_gpio))
		return dev_err_probe(dev, PTR_ERR(sm->chg_en_gpio),
				     "Failed to get SM5703 charge-enable GPIO\n");

	sm->regmap = regmap;
	sm->charge_enabled = true;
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

	psy_cfg.drv_data = sm;
	psy_cfg.fwnode = dev_fwnode(dev);
	sm->chg_psy = devm_power_supply_register(dev, &sm5703_charger_desc,
						 &psy_cfg);
	if (IS_ERR(sm->chg_psy))
		dev_warn(dev, "Failed to register SM5703 charger power_supply: %ld\n",
			 PTR_ERR(sm->chg_psy));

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

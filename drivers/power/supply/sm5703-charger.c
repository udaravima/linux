// SPDX-License-Identifier: GPL-2.0-only
/* Minimal power-supply interface for the SM5703 charger block. */
#include <linux/delay.h>
#include <linux/mfd/sm5703.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/workqueue.h>

#define SM5703_VBUS_CURRENT_MASK	0x3f
#define SM5703_CHARGE_CURRENT_MASK	0xff
#define SM5703_FLOAT_VOLTAGE_MASK	0x1f

struct sm5703_charger {
	struct sm5703 *chip;
	struct power_supply *psy;
	struct delayed_work cable_work;
	bool charge_enabled;
};

static int sm5703_charger_online(struct sm5703_charger *chg)
{
	unsigned int status;
	int ret = regmap_read(chg->chip->regmap, SM5703_STATUS5, &status);

	if (ret)
		return ret;

	return !!(status & SM5703_STATUS5_VBUSOK) &&
	       !(status & (SM5703_STATUS5_VBUSOVP | SM5703_STATUS5_VBUSUVLO));
}

static int sm5703_charger_get_property(struct power_supply *psy,
				       enum power_supply_property psp,
				       union power_supply_propval *val)
{
	struct sm5703_charger *chg = power_supply_get_drvdata(psy);
	unsigned int reg;
	int ret, online;

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		ret = sm5703_charger_online(chg);
		if (ret < 0)
			return ret;
		val->intval = ret;
		return 0;
	case POWER_SUPPLY_PROP_STATUS:
		online = sm5703_charger_online(chg);
		if (online < 0)
			return online;
		ret = regmap_read(chg->chip->regmap, SM5703_STATUS3, &reg);
		if (ret)
			return ret;
		if (!online)
			val->intval = POWER_SUPPLY_STATUS_DISCHARGING;
		else if (reg & SM5703_STATUS3_DONE)
			val->intval = POWER_SUPPLY_STATUS_FULL;
		else if (reg & SM5703_STATUS3_CHGON)
			val->intval = POWER_SUPPLY_STATUS_CHARGING;
		else if (reg & SM5703_STATUS3_TOPOFF)
			val->intval = POWER_SUPPLY_STATUS_FULL;
		else
			val->intval = POWER_SUPPLY_STATUS_NOT_CHARGING;
		return 0;
	case POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT:
		val->intval = !chg->charge_enabled;
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		ret = regmap_read(chg->chip->regmap, SM5703_VBUSCNTL, &reg);
		if (ret)
			return ret;
		val->intval = (100000 + (reg & SM5703_VBUS_CURRENT_MASK) * 50000);
		return 0;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX:
		ret = regmap_read(chg->chip->regmap, SM5703_CHGCNTL2, &reg);
		if (ret)
			return ret;
		val->intval = (100000 + (reg & SM5703_CHARGE_CURRENT_MASK) * 50000);
		return 0;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX:
		ret = regmap_read(chg->chip->regmap, SM5703_CHGCNTL3, &reg);
		if (ret)
			return ret;
		val->intval = (4120000 + (reg & SM5703_FLOAT_VOLTAGE_MASK) * 10000);
		return 0;
	default:
		return -EINVAL;
	}
}

static int sm5703_charger_set_property(struct power_supply *psy,
				       enum power_supply_property psp,
				       const union power_supply_propval *val)
{
	struct sm5703_charger *chg = power_supply_get_drvdata(psy);
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT:
		if (val->intval < 0 || val->intval > 1)
			return -EINVAL;
		chg->charge_enabled = !val->intval;
		ret = sm5703_set_charging_enabled(chg->chip, chg->charge_enabled);
		break;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		if (val->intval < 100000 || val->intval > 3250000)
			return -EINVAL;
		ret = regmap_update_bits(chg->chip->regmap, SM5703_VBUSCNTL,
					 SM5703_VBUS_CURRENT_MASK,
					 (val->intval / 1000 - 100) / 50);
		break;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX:
		if (val->intval < 100000 || val->intval > 2500000)
			return -EINVAL;
		ret = regmap_update_bits(chg->chip->regmap, SM5703_CHGCNTL2,
					 SM5703_CHARGE_CURRENT_MASK,
					 (val->intval / 1000 - 100) / 50);
		break;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX:
		if (val->intval < 4120000 || val->intval > 4430000)
			return -EINVAL;
		ret = regmap_update_bits(chg->chip->regmap, SM5703_CHGCNTL3,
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
	return psp == POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT ||
	       psp == POWER_SUPPLY_PROP_CURRENT_MAX ||
	       psp == POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX ||
	       psp == POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX;
}

static const enum power_supply_property sm5703_charger_properties[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX,
};

static void sm5703_charger_cable_work(struct work_struct *work)
{
	struct sm5703_charger *chg = container_of(to_delayed_work(work),
						  struct sm5703_charger,
						  cable_work);
	int ret;

	ret = sm5703_set_charging_enabled(chg->chip, chg->charge_enabled);
	if (ret)
		dev_err(chg->chip->dev, "failed to update charge mode: %d\n", ret);
	else
		power_supply_changed(chg->psy);

	schedule_delayed_work(&chg->cable_work, msecs_to_jiffies(5000));
}

static void sm5703_charger_cancel_work(void *data)
{
	struct sm5703_charger *chg = data;

	cancel_delayed_work_sync(&chg->cable_work);
}

static int sm5703_charger_configure(struct sm5703_charger *chg)
{
	int ret;

	/* Match the J2 vendor profile: 4.30 V, 1 A limits, AICL and 45 min stop. */
	ret = regmap_update_bits(chg->chip->regmap, SM5703_CNTL,
				 SM5703_AUTOSET_MASK, SM5703_AUTOSET_MASK);
	if (ret)
		return ret;
	ret = regmap_update_bits(chg->chip->regmap, SM5703_CHGCNTL4,
				 SM5703_AUTOSTOP_MASK, SM5703_AUTOSTOP_MASK);
	if (ret)
		return ret;
	ret = regmap_update_bits(chg->chip->regmap, SM5703_CHGCNTL5,
				 SM5703_AICLEN_MASK | SM5703_AICLTH_MASK |
				 SM5703_TOPOFF_TIMER_MASK,
				 SM5703_AICLEN_MASK | (0x03 << 5));
	if (ret)
		return ret;
	ret = regmap_update_bits(chg->chip->regmap, SM5703_CHGCNTL6,
				 SM5703_FREQSEL_MASK, 0x02 << 2);
	if (ret)
		return ret;
	return regmap_update_bits(chg->chip->regmap, SM5703_Q3LIMITCNTL,
				  SM5703_BST_IQ3LIMIT_MASK,
				  SM5703_BST_IQ3LIMIT_MASK);
}

static int sm5703_charger_probe(struct platform_device *pdev)
{
	struct power_supply_config psy_cfg = { };
	struct power_supply_desc *desc;
	struct sm5703_charger *chg;
	u32 value;
	int ret;

	chg = devm_kzalloc(&pdev->dev, sizeof(*chg), GFP_KERNEL);
	if (!chg)
		return -ENOMEM;
	chg->chip = sm5703_from_child(&pdev->dev);
	if (!chg->chip)
		return -EINVAL;
	chg->charge_enabled = true;
	platform_set_drvdata(pdev, chg);
	ret = sm5703_charger_configure(chg);
	if (ret)
		return dev_err_probe(&pdev->dev, ret, "failed to configure charger\n");

	if (!device_property_read_u32(&pdev->dev, "input-current-limit-microamp", &value)) {
		ret = regmap_update_bits(chg->chip->regmap, SM5703_VBUSCNTL,
					 SM5703_VBUS_CURRENT_MASK,
					 clamp_val((value / 1000 - 100) / 50, 0, 63));
		if (ret)
			return dev_err_probe(&pdev->dev, ret, "failed to set input current limit\n");
	}
	if (!device_property_read_u32(&pdev->dev, "constant-charge-current-max-microamp", &value)) {
		ret = regmap_update_bits(chg->chip->regmap, SM5703_CHGCNTL2,
					 SM5703_CHARGE_CURRENT_MASK,
					 clamp_val((value / 1000 - 100) / 50, 0, 48));
		if (ret)
			return dev_err_probe(&pdev->dev, ret, "failed to set charge current\n");
	}
	if (!device_property_read_u32(&pdev->dev, "constant-charge-voltage-max-microvolt", &value)) {
		ret = regmap_update_bits(chg->chip->regmap, SM5703_CHGCNTL3,
					 SM5703_FLOAT_VOLTAGE_MASK,
					 clamp_val((value / 1000 - 4120) / 10, 0, 31));
		if (ret)
			return dev_err_probe(&pdev->dev, ret, "failed to set float voltage\n");
	}

	desc = devm_kzalloc(&pdev->dev, sizeof(*desc), GFP_KERNEL);
	if (!desc)
		return -ENOMEM;
	desc->name = "sm5703-charger";
	desc->type = POWER_SUPPLY_TYPE_USB;
	desc->properties = sm5703_charger_properties;
	desc->num_properties = ARRAY_SIZE(sm5703_charger_properties);
	desc->get_property = sm5703_charger_get_property;
	desc->set_property = sm5703_charger_set_property;
	desc->property_is_writeable = sm5703_charger_property_is_writeable;
	psy_cfg.drv_data = chg;
	psy_cfg.fwnode = dev_fwnode(&pdev->dev);
	chg->psy = devm_power_supply_register(&pdev->dev, desc, &psy_cfg);
	if (IS_ERR(chg->psy))
		return dev_err_probe(&pdev->dev, PTR_ERR(chg->psy),
				     "failed to register charger power supply\n");

	INIT_DELAYED_WORK(&chg->cable_work, sm5703_charger_cable_work);
	ret = devm_add_action_or_reset(&pdev->dev, sm5703_charger_cancel_work, chg);
	if (ret)
		return ret;
	schedule_delayed_work(&chg->cable_work, msecs_to_jiffies(1000));

	return 0;
}

static const struct of_device_id sm5703_charger_of_match[] = {
	{ .compatible = "siliconmitus,sm5703-charger" },
	{ }
};
MODULE_DEVICE_TABLE(of, sm5703_charger_of_match);

static struct platform_driver sm5703_charger_driver = {
	.probe = sm5703_charger_probe,
	.driver = {
		.name = "sm5703-charger",
		.of_match_table = sm5703_charger_of_match,
	},
};
module_platform_driver(sm5703_charger_driver);

MODULE_DESCRIPTION("Silicon Mitus SM5703 charger power supply");
MODULE_LICENSE("GPL");

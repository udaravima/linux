// SPDX-License-Identifier: GPL-2.0-only
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/mfd/core.h>
#include <linux/mfd/sm5703.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/slab.h>

static const struct mfd_cell sm5703_cells[] = {
	{ .name = "sm5703-charger", .of_compatible = "siliconmitus,sm5703-charger" },
	{ .name = "sm5703-regulator", .of_compatible = "siliconmitus,sm5703-regulator" },
};

static const struct regmap_config sm5703_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	/* STATUS5 lives at 0x6b, beyond the charger control registers. */
	.max_register = SM5703_STATUS5,
	.cache_type = REGCACHE_NONE,
};

struct sm5703 *sm5703_from_child(struct device *dev)
{
	return dev_get_drvdata(dev->parent);
}
EXPORT_SYMBOL_GPL(sm5703_from_child);

static int sm5703_update_mode_locked(struct sm5703 *sm5703)
{
	unsigned int status;
	unsigned int mode;
	int ret;

	if (sm5703->vbus_enabled) {
		ret = regmap_update_bits(sm5703->regmap, SM5703_FLEDCNTL6,
					 SM5703_BSTOUT_MASK, SM5703_BSTOUT_5V);
		if (ret)
			return ret;
		ret = regmap_update_bits(sm5703->regmap, SM5703_OTGCURRENTCNTL,
				 SM5703_OTGCURRENT_MASK, SM5703_OTGCURRENT_1P2A);
		if (ret)
			return ret;
		mode = SM5703_MODE_USB_OTG;
	} else {
		ret = regmap_read(sm5703->regmap, SM5703_STATUS5, &status);
		if (ret)
			return ret;
		mode = sm5703->charging_enabled &&
		       ((status & SM5703_STATUS5_VBUSOK) &&
			    !(status & (SM5703_STATUS5_VBUSOVP |
					 SM5703_STATUS5_VBUSUVLO))) ?
		       SM5703_MODE_CHARGING_ON : SM5703_MODE_CHARGING_OFF;
	}

	ret = regmap_update_bits(sm5703->regmap, SM5703_CNTL,
				 SM5703_OPERATION_MODE_MASK, mode);
	if (!ret && sm5703->charge_enable_gpio)
		gpiod_set_value_cansleep(sm5703->charge_enable_gpio,
					 mode == SM5703_MODE_CHARGING_ON);

	return ret;
}

int sm5703_set_charging_enabled(struct sm5703 *sm5703, bool enabled)
{
	int ret;

	mutex_lock(&sm5703->lock);
	sm5703->charging_enabled = enabled;
	ret = sm5703_update_mode_locked(sm5703);
	mutex_unlock(&sm5703->lock);

	return ret;
}
EXPORT_SYMBOL_GPL(sm5703_set_charging_enabled);

int sm5703_set_vbus_enabled(struct sm5703 *sm5703, bool enabled)
{
	int ret;

	mutex_lock(&sm5703->lock);
	sm5703->vbus_enabled = enabled;
	ret = sm5703_update_mode_locked(sm5703);
	mutex_unlock(&sm5703->lock);

	return ret;
}
EXPORT_SYMBOL_GPL(sm5703_set_vbus_enabled);

static int sm5703_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct sm5703 *sm5703;
	struct gpio_desc *reset_gpio;
	unsigned int mode;
	int ret;

	sm5703 = devm_kzalloc(dev, sizeof(*sm5703), GFP_KERNEL);
	if (!sm5703)
		return -ENOMEM;

	sm5703->dev = dev;
	reset_gpio = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(reset_gpio))
		return dev_err_probe(dev, PTR_ERR(reset_gpio),
				     "failed to get reset GPIO\n");
	sm5703->charge_enable_gpio = devm_gpiod_get_optional(dev,
			"charge-enable", GPIOD_OUT_LOW);
	if (IS_ERR(sm5703->charge_enable_gpio))
		return dev_err_probe(dev, PTR_ERR(sm5703->charge_enable_gpio),
				     "failed to get charger enable GPIO\n");
	mutex_init(&sm5703->lock);
	sm5703->regmap = devm_regmap_init_i2c(client, &sm5703_regmap_config);
	if (IS_ERR(sm5703->regmap))
		return dev_err_probe(dev, PTR_ERR(sm5703->regmap),
				     "failed to create register map\n");

	ret = regmap_read(sm5703->regmap, SM5703_CNTL, &mode);
	if (ret)
		return dev_err_probe(dev, ret, "failed to read operation mode\n");
	sm5703->charging_enabled = (mode & SM5703_OPERATION_MODE_MASK) ==
				   SM5703_MODE_CHARGING_ON;
	sm5703->vbus_enabled = (mode & SM5703_OPERATION_MODE_MASK) ==
			      SM5703_MODE_USB_OTG;
	i2c_set_clientdata(client, sm5703);

	ret = devm_mfd_add_devices(dev, PLATFORM_DEVID_AUTO, sm5703_cells,
				   ARRAY_SIZE(sm5703_cells), NULL, 0, NULL);
	if (ret)
		return dev_err_probe(dev, ret, "failed to add SM5703 functions\n");

	return 0;
}

static const struct of_device_id sm5703_of_match[] = {
	{ .compatible = "siliconmitus,sm5703-mfd" },
	{ }
};
MODULE_DEVICE_TABLE(of, sm5703_of_match);

static struct i2c_driver sm5703_driver = {
	.driver = {
		.name = "sm5703-core",
		.of_match_table = sm5703_of_match,
	},
	.probe = sm5703_probe,
};
module_i2c_driver(sm5703_driver);

MODULE_DESCRIPTION("Silicon Mitus SM5703 core driver");
MODULE_LICENSE("GPL");

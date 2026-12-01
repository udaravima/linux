// SPDX-License-Identifier: GPL-2.0-only
/*
 * ABOV A96T316AU capacitive touch key MCU
 *
 * Minimal input driver for the two capacitive keys (back and recent) driven
 * by the A96T316AU.  The register map and button encoding come from the
 * downstream Samsung driver.  Firmware flashing, the SAR/grip sensor, the
 * LED light table and the Samsung sysfs attributes are intentionally not
 * implemented here.
 */

#include <linux/delay.h>
#include <linux/err.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>

#define A96T316_REG_BTNSTATUS		0x00
#define A96T316_REG_FW_VER		0x01
#define A96T316_REG_BTNSTATUS_NEW	0x07
#define A96T316_REG_SW_RESET		0x1a

#define A96T316_BTN_RECENT_MASK		0x03
#define A96T316_BTN_BACK_MASK		0x0c
#define A96T316_BTN_BACK_SHIFT		2
#define A96T316_BTN_PRESS		0x02

#define A96T316_FW_PATH			"abov/a96t316au_j2y18.fw"
#define A96T316_DRIVER_NAME		"a96t316au"

struct a96t316_data {
	struct i2c_client *client;
	struct input_dev *input;
};

static irqreturn_t a96t316_irq_thread(int irq, void *priv)
{
	struct a96t316_data *data = priv;
	int ret, status, recent, back;

	ret = i2c_smbus_read_byte_data(data->client,
				       A96T316_REG_BTNSTATUS_NEW);
	if (ret < 0) {
		dev_err_ratelimited(&data->client->dev,
				    "failed to read button status: %d\n", ret);
		return IRQ_HANDLED;
	}

	status = ret;
	recent = status & A96T316_BTN_RECENT_MASK;
	back = (status & A96T316_BTN_BACK_MASK) >> A96T316_BTN_BACK_SHIFT;

	if (recent)
		input_report_key(data->input, KEY_APPSELECT,
				 recent == A96T316_BTN_PRESS);

	if (back)
		input_report_key(data->input, KEY_BACK,
				 back == A96T316_BTN_PRESS);

	input_sync(data->input);

	return IRQ_HANDLED;
}

static int a96t316_probe(struct i2c_client *client)
{
	struct a96t316_data *data;
	struct gpio_desc *power;
	const struct firmware *fw;
	struct input_dev *input;
	int ret, fw_ver;

	data = devm_kzalloc(&client->dev, sizeof(*data), GFP_KERNEL);
	if (!data)
		return -ENOMEM;

	data->client = client;
	i2c_set_clientdata(client, data);

	power = devm_gpiod_get_optional(&client->dev, "power",
					GPIOD_OUT_HIGH);
	if (IS_ERR(power))
		return dev_err_probe(&client->dev, PTR_ERR(power),
				     "failed to get power GPIO\n");

	if (power)
		msleep(50);

	ret = i2c_smbus_read_byte_data(client, A96T316_REG_FW_VER);
	if (ret < 0) {
		dev_err(&client->dev, "failed to read firmware version: %d\n",
			ret);
		return ret;
	}

	fw_ver = ret;
	dev_info(&client->dev, "firmware version 0x%02x\n", fw_ver);

	ret = request_firmware(&fw, A96T316_FW_PATH, &client->dev);
	if (ret) {
		dev_warn(&client->dev, "firmware %s not available: %d\n",
			 A96T316_FW_PATH, ret);
	} else {
		dev_info(&client->dev,
			 "loaded %s (%zu bytes), running version 0x%02x\n",
			 A96T316_FW_PATH, fw->size, fw_ver);
		release_firmware(fw);
	}

	input = devm_input_allocate_device(&client->dev);
	if (!input)
		return -ENOMEM;

	input->name = "ABOV A96T316AU touch keys";
	input->phys = "abov/a96t316au/input0";
	input->id.bustype = BUS_I2C;
	input->dev.parent = &client->dev;

	input_set_capability(input, EV_KEY, KEY_BACK);
	input_set_capability(input, EV_KEY, KEY_APPSELECT);

	data->input = input;

	ret = input_register_device(input);
	if (ret)
		return ret;

	if (client->irq <= 0) {
		dev_err(&client->dev, "missing interrupt\n");
		return -EINVAL;
	}

	ret = request_threaded_irq(client->irq, NULL, a96t316_irq_thread,
				   IRQF_TRIGGER_FALLING | IRQF_ONESHOT,
				   A96T316_DRIVER_NAME, data);
	if (ret) {
		dev_err(&client->dev, "failed to request IRQ %d: %d\n",
			client->irq, ret);
		return ret;
	}

	return 0;
}

static void a96t316_remove(struct i2c_client *client)
{
	struct a96t316_data *data = i2c_get_clientdata(client);

	if (client->irq > 0)
		free_irq(client->irq, data);
}

static const struct of_device_id a96t316_of_match[] = {
	{ .compatible = "abov,a96t316au" },
	{ }
};
MODULE_DEVICE_TABLE(of, a96t316_of_match);

static const struct i2c_device_id a96t316_id[] = {
	{ "a96t316au", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, a96t316_id);

static struct i2c_driver a96t316_driver = {
	.driver = {
		.name = "a96t316au",
		.of_match_table = a96t316_of_match,
	},
	.probe = a96t316_probe,
	.remove = a96t316_remove,
	.id_table = a96t316_id,
};
module_i2c_driver(a96t316_driver);

MODULE_DESCRIPTION("ABOV A96T316AU capacitive touch key driver");
MODULE_LICENSE("GPL");

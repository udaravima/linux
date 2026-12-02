// SPDX-License-Identifier: GPL-2.0-only
/*
 * ABOV A96T316AU Capacitive Touchkey Driver (I2C @ 0x20)
 * Samsung Galaxy J2 Pro 2018 (SM-J250Y / j2y18lte)
 */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regulator/consumer.h>

#define ABOV_REG_FW_VER		0x01
#define ABOV_REG_BTNSTATUS_NEW	0x07
#define ABOV_RESET_DELAY_MS	150

struct abov_tkey {
	struct i2c_client *client;
	struct input_dev *input;
	struct regulator *vdd;
	u32 keycodes[2];
};

/*
 * A96T316AU requires a STOP between the register-address write and the
 * data read (separate 1-message transfers rather than SMBus repeated START).
 */
static int abov_tkey_read_reg(struct i2c_client *client, u8 reg, u8 *val)
{
	struct i2c_msg msg;
	int ret = -EIO;
	int retry;

	msg.addr = client->addr;
	msg.flags = 0;
	msg.len = 1;
	msg.buf = &reg;

	for (retry = 0; retry < 3; retry++) {
		ret = i2c_transfer(client->adapter, &msg, 1);
		if (ret == 1)
			break;
		msleep(10);
	}
	if (ret != 1)
		return ret < 0 ? ret : -EIO;

	msg.flags = I2C_M_RD;
	msg.len = 1;
	msg.buf = val;

	for (retry = 0; retry < 3; retry++) {
		ret = i2c_transfer(client->adapter, &msg, 1);
		if (ret == 1)
			return 0;
		msleep(10);
	}

	return ret < 0 ? ret : -EIO;
}

static irqreturn_t abov_tkey_irq(int irq, void *dev_id)
{
	struct abov_tkey *tk = dev_id;
	u8 val = 0;
	int ret;
	int menu_data, back_data;

	ret = abov_tkey_read_reg(tk->client, ABOV_REG_BTNSTATUS_NEW, &val);
	if (ret < 0) {
		dev_err(&tk->client->dev, "Failed to read key status: %d\n", ret);
		return IRQ_HANDLED;
	}

	menu_data = val & 0x03;
	back_data = (val >> 2) & 0x03;

	if (menu_data)
		input_report_key(tk->input, tk->keycodes[0], !(menu_data % 2));
	if (back_data)
		input_report_key(tk->input, tk->keycodes[1], !(back_data % 2));

	input_sync(tk->input);

	return IRQ_HANDLED;
}

static void abov_tkey_power_off(void *data)
{
	struct abov_tkey *tk = data;

	regulator_disable(tk->vdd);
}

static int abov_tkey_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct abov_tkey *tk;
	u8 fw_ver = 0, dummy = 0;
	int ret;

	tk = devm_kzalloc(dev, sizeof(*tk), GFP_KERNEL);
	if (!tk)
		return -ENOMEM;

	tk->client = client;
	tk->keycodes[0] = KEY_APPSELECT;
	tk->keycodes[1] = KEY_BACK;
	of_property_read_u32_array(dev->of_node, "linux,keycodes", tk->keycodes, 2);

	tk->vdd = devm_regulator_get(dev, "vdd");
	if (IS_ERR(tk->vdd))
		return dev_err_probe(dev, PTR_ERR(tk->vdd), "Failed to get vdd\n");

	ret = regulator_enable(tk->vdd);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to enable vdd\n");

	ret = devm_add_action_or_reset(dev, abov_tkey_power_off, tk);
	if (ret)
		return ret;

	msleep(ABOV_RESET_DELAY_MS);

	ret = abov_tkey_read_reg(client, ABOV_REG_FW_VER, &fw_ver);
	if (ret < 0)
		return dev_err_probe(dev, ret, "Failed to probe ABOV touchkey\n");

	/* Clear any pending latched key event before enabling IRQ */
	abov_tkey_read_reg(client, ABOV_REG_BTNSTATUS_NEW, &dummy);

	dev_info(dev, "ABOV A96T316 touchkey detected (fw=0x%02x)\n", fw_ver);

	tk->input = devm_input_allocate_device(dev);
	if (!tk->input)
		return -ENOMEM;

	tk->input->name = "ABOV A96T316 Touchkeys";
	tk->input->phys = "input/touchkey";
	tk->input->id.bustype = BUS_I2C;
	tk->input->keycode = tk->keycodes;
	tk->input->keycodesize = sizeof(tk->keycodes[0]);
	tk->input->keycodemax = ARRAY_SIZE(tk->keycodes);

	input_set_capability(tk->input, EV_KEY, tk->keycodes[0]);
	input_set_capability(tk->input, EV_KEY, tk->keycodes[1]);

	ret = input_register_device(tk->input);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to register touchkey input\n");

	ret = devm_request_threaded_irq(dev, client->irq, NULL, abov_tkey_irq,
					IRQF_TRIGGER_FALLING | IRQF_ONESHOT,
					"abov-touchkey", tk);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to request IRQ\n");

	return 0;
}

static const struct of_device_id abov_tkey_of_match[] = {
	{ .compatible = "abov,a96t316" },
	{ }
};
MODULE_DEVICE_TABLE(of, abov_tkey_of_match);

static struct i2c_driver abov_tkey_driver = {
	.driver = {
		.name = "abov-a96t316",
		.of_match_table = abov_tkey_of_match,
	},
	.probe = abov_tkey_probe,
};
module_i2c_driver(abov_tkey_driver);

MODULE_AUTHOR("Samsung J2Y Mainline Port");
MODULE_DESCRIPTION("ABOV A96T316AU Capacitive Touchkey Driver");
MODULE_LICENSE("GPL");

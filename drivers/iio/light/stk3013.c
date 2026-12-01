// SPDX-License-Identifier: GPL-2.0-only
/*
 * Sensortek STK3013 proximity sensor
 *
 * Minimal IIO proximity driver for the STK3013.  The register layout is
 * taken from the downstream Samsung driver (drivers/sensors/stk3013.c).
 * Only proximity data is exported; ambient light and the Samsung-specific
 * calibration/sysfs interfaces are intentionally left out.
 */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/regulator/consumer.h>

#include <linux/iio/iio.h>

#define STK3013_REG_STATE	0x00
#define STK3013_REG_PSCTRL	0x01
#define STK3013_REG_LEDCTRL	0x03
#define STK3013_REG_INT		0x04
#define STK3013_REG_WAIT	0x05
#define STK3013_REG_THDH	0x06
#define STK3013_REG_THDL	0x08
#define STK3013_REG_FLAG	0x10
#define STK3013_REG_DATA	0x11
#define STK3013_REG_OFFSET	0x15
#define STK3013_REG_PID		0x3e
#define STK3013_REG_SW_RESET	0x80

#define STK3013_STATE_DEFAULT	0x2d
#define STK3013_PSCTRL_DEFAULT	0x71
#define STK3013_LEDCTRL_DEFAULT	0xbf
#define STK3013_WAIT_DEFAULT	0x03
#define STK3013_THDH_DEFAULT	0x0014
#define STK3013_THDL_DEFAULT	0x000a
#define STK3013_OFFSET_DEFAULT	0x0003
#define STK3013_INT_PS_EN	0x01

#define STK3013_PID_MASK	0xf0
#define STK3013_PID_10		0x10
#define STK3013_PID_20		0x20
#define STK3013_PID_30		0x30

#define STK3013_DRIVER_NAME	"stk3013"

struct stk3013_data {
	struct i2c_client *client;
	struct mutex lock;
};

static int stk3013_read_word(struct i2c_client *client, u8 reg)
{
	int hi, lo;

	hi = i2c_smbus_read_byte_data(client, reg);
	if (hi < 0)
		return hi;

	lo = i2c_smbus_read_byte_data(client, reg + 1);
	if (lo < 0)
		return lo;

	return (hi << 8) | lo;
}

static int stk3013_write_word(struct i2c_client *client, u8 reg, u16 val)
{
	int ret;

	ret = i2c_smbus_write_byte_data(client, reg, val >> 8);
	if (ret < 0)
		return ret;

	return i2c_smbus_write_byte_data(client, reg + 1, val & 0xff);
}

static int stk3013_read_raw(struct iio_dev *indio_dev,
			    const struct iio_chan_spec *chan,
			    int *val, int *val2, long mask)
{
	struct stk3013_data *data = iio_priv(indio_dev);
	int ret;

	switch (mask) {
	case IIO_CHAN_INFO_RAW:
		mutex_lock(&data->lock);
		ret = stk3013_read_word(data->client, STK3013_REG_DATA);
		mutex_unlock(&data->lock);
		if (ret < 0)
			return ret;

		*val = ret;
		return IIO_VAL_INT;
	default:
		return -EINVAL;
	}
}

static const struct iio_info stk3013_info = {
	.read_raw = stk3013_read_raw,
};

static const struct iio_chan_spec stk3013_channels[] = {
	{
		.type = IIO_PROXIMITY,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	},
};

static irqreturn_t stk3013_irq_thread(int irq, void *priv)
{
	struct iio_dev *indio_dev = priv;
	struct stk3013_data *data = iio_priv(indio_dev);
	int ret;

	mutex_lock(&data->lock);
	/* Reading FLAG acknowledges the proximity interrupt. */
	ret = i2c_smbus_read_byte_data(data->client, STK3013_REG_FLAG);
	if (ret >= 0)
		stk3013_read_word(data->client, STK3013_REG_DATA);
	mutex_unlock(&data->lock);

	return IRQ_HANDLED;
}

static int stk3013_init(struct stk3013_data *data)
{
	struct i2c_client *client = data->client;
	int ret, pid;

	ret = i2c_smbus_write_byte_data(client, STK3013_REG_SW_RESET, 0x00);
	if (ret < 0)
		return ret;
	msleep(10);

	pid = i2c_smbus_read_byte_data(client, STK3013_REG_PID);
	if (pid < 0)
		return pid;

	switch (pid & STK3013_PID_MASK) {
	case STK3013_PID_10:
	case STK3013_PID_20:
	case STK3013_PID_30:
		break;
	default:
		dev_err(&client->dev, "unsupported PID 0x%02x\n", pid);
		return -ENODEV;
	}

	dev_info(&client->dev, "STK3013 proximity sensor, PID 0x%02x\n", pid);

	ret = i2c_smbus_write_byte_data(client, STK3013_REG_PSCTRL,
					STK3013_PSCTRL_DEFAULT);
	if (ret < 0)
		return ret;

	ret = i2c_smbus_write_byte_data(client, STK3013_REG_LEDCTRL,
					STK3013_LEDCTRL_DEFAULT);
	if (ret < 0)
		return ret;

	ret = i2c_smbus_write_byte_data(client, STK3013_REG_WAIT,
					STK3013_WAIT_DEFAULT);
	if (ret < 0)
		return ret;

	ret = stk3013_write_word(client, STK3013_REG_THDH, STK3013_THDH_DEFAULT);
	if (ret < 0)
		return ret;

	ret = stk3013_write_word(client, STK3013_REG_THDL, STK3013_THDL_DEFAULT);
	if (ret < 0)
		return ret;

	ret = stk3013_write_word(client, STK3013_REG_OFFSET,
				 STK3013_OFFSET_DEFAULT);
	if (ret < 0)
		return ret;

	ret = i2c_smbus_write_byte_data(client, STK3013_REG_INT,
					STK3013_INT_PS_EN);
	if (ret < 0)
		return ret;

	return i2c_smbus_write_byte_data(client, STK3013_REG_STATE,
					 STK3013_STATE_DEFAULT);
}

static int stk3013_probe(struct i2c_client *client)
{
	struct iio_dev *indio_dev;
	struct stk3013_data *data;
	int ret;

	indio_dev = devm_iio_device_alloc(&client->dev, sizeof(*data));
	if (!indio_dev)
		return -ENOMEM;

	data = iio_priv(indio_dev);
	data->client = client;
	mutex_init(&data->lock);
	i2c_set_clientdata(client, indio_dev);

	/*
	 * The sensor is powered from the switchable SM5703 LDO1 rail, so it
	 * must be enabled before the first I2C access.  vddio/vled are already
	 * always-on rails on this board but are handled for completeness.
	 */
	ret = devm_regulator_get_enable_optional(&client->dev, "vdd");
	if (ret && ret != -ENODEV)
		return dev_err_probe(&client->dev, ret, "failed to enable vdd\n");

	ret = devm_regulator_get_enable_optional(&client->dev, "vddio");
	if (ret && ret != -ENODEV)
		return dev_err_probe(&client->dev, ret, "failed to enable vddio\n");

	ret = devm_regulator_get_enable_optional(&client->dev, "vled");
	if (ret && ret != -ENODEV)
		return dev_err_probe(&client->dev, ret, "failed to enable vled\n");

	msleep(10);

	indio_dev->name = STK3013_DRIVER_NAME;
	indio_dev->info = &stk3013_info;
	indio_dev->modes = INDIO_DIRECT_MODE;
	indio_dev->channels = stk3013_channels;
	indio_dev->num_channels = ARRAY_SIZE(stk3013_channels);

	ret = stk3013_init(data);
	if (ret < 0)
		return ret;

	if (client->irq > 0) {
		ret = request_threaded_irq(client->irq, NULL,
					   stk3013_irq_thread,
					   IRQF_TRIGGER_FALLING | IRQF_ONESHOT,
					   STK3013_DRIVER_NAME, indio_dev);
		if (ret) {
			dev_err(&client->dev, "failed to request IRQ %d: %d\n",
				client->irq, ret);
			goto err_standby;
		}
	}

	ret = iio_device_register(indio_dev);
	if (ret < 0) {
		dev_err(&client->dev, "failed to register IIO device: %d\n", ret);
		goto err_free_irq;
	}

	return 0;

err_free_irq:
	if (client->irq > 0)
		free_irq(client->irq, indio_dev);
err_standby:
	i2c_smbus_write_byte_data(client, STK3013_REG_STATE, 0x00);
	return ret;
}

static void stk3013_remove(struct i2c_client *client)
{
	struct iio_dev *indio_dev = i2c_get_clientdata(client);

	iio_device_unregister(indio_dev);

	if (client->irq > 0)
		free_irq(client->irq, indio_dev);

	i2c_smbus_write_byte_data(client, STK3013_REG_STATE, 0x00);
}

static const struct of_device_id stk3013_of_match[] = {
	{ .compatible = "sensortek,stk3013" },
	{ }
};
MODULE_DEVICE_TABLE(of, stk3013_of_match);

static const struct i2c_device_id stk3013_id[] = {
	{ "stk3013", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, stk3013_id);

static struct i2c_driver stk3013_driver = {
	.driver = {
		.name = "stk3013",
		.of_match_table = stk3013_of_match,
	},
	.probe = stk3013_probe,
	.remove = stk3013_remove,
	.id_table = stk3013_id,
};
module_i2c_driver(stk3013_driver);

MODULE_DESCRIPTION("Sensortek STK3013 proximity sensor");
MODULE_LICENSE("GPL");

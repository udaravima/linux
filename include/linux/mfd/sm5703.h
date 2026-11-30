/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __LINUX_MFD_SM5703_H
#define __LINUX_MFD_SM5703_H

#include <linux/bitops.h>
#include <linux/device.h>
#include <linux/gpio/consumer.h>
#include <linux/mutex.h>
#include <linux/regmap.h>

#define SM5703_IRQ_STATUS2		0x09
#define SM5703_STATUS3			0x0a
#define SM5703_STATUS5			0x6b
#define SM5703_CNTL			0x0c
#define SM5703_VBUSCNTL			0x0d
#define SM5703_CHGCNTL2			0x0f
#define SM5703_CHGCNTL3			0x10
#define SM5703_CHGCNTL4			0x11
#define SM5703_CHGCNTL5			0x12
#define SM5703_CHGCNTL6			0x13
#define SM5703_Q3LIMITCNTL		0x66
#define SM5703_OTGCURRENTCNTL		0x60
#define SM5703_FLEDCNTL6		0x19
#define SM5703_LDO1			0x1a
#define SM5703_LDO2			0x1b
#define SM5703_LDO3			0x1c
#define SM5703_BUCK			0x1d
#define SM5703_DEVICE_ID		0x1e

#define SM5703_OPERATION_MODE_MASK	0x07
#define SM5703_MODE_SUSPEND		0x00
#define SM5703_MODE_CHARGING_OFF	0x04
#define SM5703_MODE_CHARGING_ON		0x05
#define SM5703_MODE_USB_OTG		0x07
#define SM5703_STATUS5_VBUSOVP		BIT(7)
#define SM5703_STATUS5_VBUSUVLO		BIT(6)
#define SM5703_STATUS5_VBUSOK		BIT(5)
#define SM5703_STATUS3_CHGON		BIT(0)
#define SM5703_STATUS3_TOPOFF		BIT(2)
#define SM5703_STATUS3_DONE		BIT(3)
#define SM5703_AUTOSET_MASK		BIT(4)
#define SM5703_AUTOSTOP_MASK		BIT(7)
#define SM5703_AICLEN_MASK		BIT(7)
#define SM5703_AICLTH_MASK		GENMASK(2, 0)
#define SM5703_TOPOFF_TIMER_MASK	GENMASK(6, 5)
#define SM5703_FREQSEL_MASK		GENMASK(3, 2)
#define SM5703_BST_IQ3LIMIT_MASK	BIT(7)
#define SM5703_BSTOUT_MASK		0x0f
#define SM5703_BSTOUT_5V		0x0a
#define SM5703_OTGCURRENT_MASK		0x03
#define SM5703_OTGCURRENT_1P2A		0x03

struct sm5703 {
	struct device *dev;
	struct regmap *regmap;
	struct gpio_desc *charge_enable_gpio;
	struct mutex lock;
	bool charging_enabled;
	bool vbus_enabled;
};

struct sm5703 *sm5703_from_child(struct device *dev);
int sm5703_set_charging_enabled(struct sm5703 *sm5703, bool enabled);
int sm5703_set_vbus_enabled(struct sm5703 *sm5703, bool enabled);

#endif

// SPDX-License-Identifier: BSD-3-Clause
/* Copyright (c) 2026 zt.tmzt <zt.tmzt@gmail.com> */

/*
 * lk2nd gpio supplier for the PM8058 (msm7x30), used for &pmic GPIOs in the
 * device DTS (e.g. the HTC Speedy volume rocker on GPIO 27/29).
 *
 * Only reads are implemented: HBOOT already configures these pins as inputs,
 * and -- like the rest of this bring-up -- we just reuse that state. The
 * PM8058 GPIO *input level* is not exposed in the GPIO config block
 * (0x150+n); mainline pm8xxx_gpio_get() instead reads it from the PMIC IRQ
 * real-time status. Each GPIO N maps to PMIC IRQ (N-1)+0xC0, so its level is
 * bit (irq % 8) of RT-status block (irq / 8). This mirrors the SSBI read in
 * target/htcspeedy/init.c (target_volume_up()/down()).
 */

#include <bits.h>
#include <debug.h>
#include <stdint.h>

#include <dev/ssbi.h>

#include <lk2nd/hw/gpio.h>

#include "supplier.h"

#define PM8058_IRQ_BLK_SEL	0x1C0	/* SSBI_REG_ADDR_IRQ_BASE(0x1BB) + 5 */
#define PM8058_IRQ_RT_STATUS	0x1C3	/* + 8: real-time line levels */

/* PM8058 GPIO N is wired to PMIC IRQ (N-1)+0xC0. */
#define PM8058_GPIO_IRQ(pin)	(((pin) - 1) + 0xC0)

static unsigned char pm8058_irq_rt_status(unsigned char block)
{
	unsigned char rt = 0xff;	/* default "high/released" if the read fails */

	i2c_ssbi_write_bytes(&block, 1, PM8058_IRQ_BLK_SEL);
	i2c_ssbi_read_bytes(&rt, 1, PM8058_IRQ_RT_STATUS);
	return rt;
}

int lk2nd_gpio_pmic_config(uint32_t num, int flags)
{
	/*
	 * The pins we read (volume keys) are already set up as inputs by HBOOT,
	 * and the RT-status read below needs no configuration. Programming the
	 * PM8058 GPIO config block is not implemented; accept the request so
	 * gpiol_get() succeeds.
	 */
	return 0;
}

int lk2nd_gpio_pmic_set_dir(uint32_t num, bool oe, bool on)
{
	dprintf(CRITICAL, "gpio_pm8058: set_dir is not supported!\n");
	return -1;
}

void lk2nd_gpio_pmic_set(uint32_t num, bool on)
{
	dprintf(CRITICAL, "gpio_pm8058: set is not supported!\n");
}

bool lk2nd_gpio_pmic_get(uint32_t num)
{
	unsigned int irq = PM8058_GPIO_IRQ(PMIC_GPIO_NUM_PIN(num));
	unsigned char rt = pm8058_irq_rt_status(irq >> 3);

	/* Raw line level; gpiol_is_asserted() applies GPIO_ACTIVE_LOW. */
	return (rt >> (irq & 0x7)) & 1;
}

bool lk2nd_gpio_pmic_pon_get(uint32_t num)
{
	dprintf(CRITICAL, "gpio_pm8058: PON key %d is not supported.\n",
		PMIC_GPIO_NUM_PIN(num));
	return false;
}

// SPDX-License-Identifier: BSD-3-Clause
/*
 * MSM7x30 GPIO backend for the lk2nd gpio supplier API.
 *
 * The mainline lk2nd tlmm.c assumes the modern per-pin TLMM register layout
 * (GPIO_CONFIG_ADDR / GPIO_IN_OUT_ADDR, one config + one in/out register per
 * pin). MSM7x30 instead has a *banked* GPIO controller (GPIO_OUT_n / GPIO_OE_n
 * / GPIO_IN_n, each covering a range of pins), already wrapped by
 * platform/msm7x30/gpio.c (gpio_config/gpio_set/gpio_get).
 *
 * On MSM7x30 the pin mux / pull / drive-strength are owned by the modem (PCOM
 * RPC) and pre-configured by HBOOT, so this writel-only backend implements just
 * direction + value + read -- which is all lk2nd needs (gpio-keys, gpio-leds,
 * fixed regulators). It deliberately ignores the pull/drive bits in @flags.
 */

#include <dev/gpio.h>
#include <stdbool.h>
#include <stdint.h>

#include <lk2nd/hw/gpio.h>

#include "supplier.h"

int lk2nd_gpio_tlmm_config(uint32_t num, int flags)
{
	if (flags & GPIOL_FLAGS_OUT) {
		/* drive the requested level before enabling the output */
		gpio_set(num, !!(flags & GPIOL_FLAGS_ASSERTED));
		gpio_config(num, GPIO_OUTPUT);
	} else {
		gpio_config(num, GPIO_INPUT);
	}
	return 0;
}

void lk2nd_gpio_tlmm_output_enable(uint32_t num, bool oe)
{
	gpio_config(num, oe ? GPIO_OUTPUT : GPIO_INPUT);
}

void lk2nd_gpio_tlmm_set(uint32_t num, bool on)
{
	gpio_set(num, on);
}

bool lk2nd_gpio_tlmm_get(uint32_t num)
{
	return !!gpio_get(num);
}

/*
 * The PMIC (PM8058, via SSBI) GPIO supplier -- used for the &pmic pins in the
 * device DTS, e.g. the volume rocker the boot menu reads -- lives in pm8058.c.
 */

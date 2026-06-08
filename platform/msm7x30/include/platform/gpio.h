/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * msm7x30 GPIO definitions.
 *
 * The register map and GPIO_CFG()/direction/pull/drive macros for msm7x30 live
 * in gpio_hw.h next to the platform sources. <dev/gpio.h> pulls in
 * <platform/gpio.h>, so provide it here as a thin wrapper to avoid duplicating
 * (and risking a divergent redefinition of) those macros.
 */
#ifndef __PLATFORM_MSM7X30_GPIO_H
#define __PLATFORM_MSM7X30_GPIO_H

#include "../../gpio_hw.h"

#endif
